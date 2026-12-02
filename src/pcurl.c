#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <curl/curl.h>
#include <getopt.h>

// User-Agent sent in every request: libcurl sends none by default, and some servers reject requests without it
#define USER_AGENT "pcurl/1.0"

// What the server answers when asked for the file before downloading it
typedef struct {
    CURLcode result;        // Result of the request
    long http_code;         // HTTP status code (0 if the server did not answer)
    curl_off_t file_size;   // Size of the file in bytes (-1 if unknown)
    int accepts_ranges;     // 1 if the server supports byte ranges
    size_t body_bytes;      // Bytes of body received (the range request only expects the first byte of the file)
} ServerInfo;

// Callback structure to write on disk
typedef struct {
    int fd;
    off_t offset;
    off_t *downloaded_ptr; // Pointer to update thread download progress without locks
} WriteInfo;

// Data structure for each thread
typedef struct {
    const char *url;
    const char *filename;
    off_t start;
    off_t end;
    int thread_id;
    int success;
    off_t downloaded; // Bytes downloaded by this specific thread
} ThreadData;

// Data structure to monitor threads progress
typedef struct {
    ThreadData *threads;
    int num_chunks;
    off_t file_size;
    int *is_running;
} MonitorData;


// Helper function to format bytes into a human-readable string
void format_size(off_t bytes, char *output, size_t max_len) {
    const char *sizes[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    int order = 0;
    double double_bytes = (double)bytes;

    while (double_bytes >= 1024 && order < 4) {
        order++;
        double_bytes /= 1024;
    }
    snprintf(output, max_len, "%.2f %s", double_bytes, sizes[order]);
}


void print_usage(const char *prog_name) {
    printf("Usage: %s -u <URL> [OPTIONS]\n\n", prog_name);
    printf("A high-performance parallel file downloader using libcurl.\n\n");
    printf("Options:\n");
    printf("  -u, --url <URL>           Target URL to download the file (required)\n");
    printf("  -o, --output-file <FILE>  Name of the output file (optional, default: extracted from URL)\n");
    printf("  -c, --chunks <NUM>        Number of concurrent chunks/threads (optional, default: CPU cores * 2)\n");
    printf("  -s, --silent              Silent mode, suppresses all non-error output (optional)\n");
    printf("  -h, --help                Show this help message and exit\n\n");
    printf("Examples:\n");
    printf("  %s -u https://example.com/file.zip\n", prog_name);
    printf("  %s -u https://example.com/file.zip -o custom_name.zip -c 16\n", prog_name);
}


// Callback to read the headers of the server (Case-Insensitive): whether it accepts byte ranges (Accept-Ranges) and,
// in the answer to a range request, the size of the file (Content-Range: bytes 0-0/<size>)
size_t header_callback(char *buffer, size_t size, size_t nitems, void *userdata) {
    size_t total = size * nitems;
    ServerInfo *info = (ServerInfo *)userdata;

    // libcurl does not end the header with '\0': copy it to use string functions safely
    char header[256];
    size_t len = total < sizeof(header) - 1 ? total : sizeof(header) - 1;
    memcpy(header, buffer, len);
    header[len] = '\0';

    if (strncasecmp(header, "Accept-Ranges:", 14) == 0) {
        if (strcasestr(header, "bytes") != NULL) {
            info->accepts_ranges = 1;
        }
    } else if (strncasecmp(header, "Content-Range:", 14) == 0) {
        const char *slash = strchr(header, '/');
        if (slash) {
            long long file_size = strtoll(slash + 1, NULL, 10); // "*" (unknown size) gives 0
            if (file_size > 0) {
                info->file_size = (curl_off_t)file_size;
            }
        }
    }
    return total;
}


// Callback for the body of the range request: it only expects the first byte of the file, so it stops the transfer
// if the server sends more (it ignores the range and sends the whole file)
size_t probe_body_callback(void *ptr, size_t size, size_t nmemb, void *userdata) {
    (void)ptr;
    size_t total = size * nmemb;
    ServerInfo *info = (ServerInfo *)userdata;

    info->body_bytes += total;
    return info->body_bytes <= 1 ? total : 0;
}


// Asks the server for the size of the file and whether it accepts byte ranges, with a HEAD request or, if
// use_range, with a request of the first byte of the file (Range: bytes=0-0), for the servers that reject HEAD requests
void probe_server(const char *url, int use_range, ServerInfo *info) {
    info->result = CURLE_FAILED_INIT;
    info->http_code = 0;
    info->file_size = -1;
    info->accepts_ranges = 0;
    info->body_bytes = 0;

    CURL *curl = curl_easy_init();
    if (!curl) {
        return;
    }
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, USER_AGENT);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_callback);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, info);
    if (use_range) {
        curl_easy_setopt(curl, CURLOPT_RANGE, "0-0");
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, probe_body_callback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, info);
    } else {
        curl_easy_setopt(curl, CURLOPT_NOBODY, 1L); // HEAD request, it doesn't download body
    }

    info->result = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &info->http_code);

    if (use_range) {
        // The server accepts ranges if it answers with just the requested byte (206 Partial Content), and the size of
        // the file comes in Content-Range (read by header_callback)
        info->accepts_ranges = (info->http_code == 206);
    }
    // Size of the file from Content-Length: in the answer to the HEAD request, or to the range request if the server
    // ignored the range and started sending the whole file (200 OK)
    if (!use_range || info->http_code == 200) {
        // 0x073700 (0x07=7, 0x37=55, 0x00=0 -> 7.55.0).
        #if LIBCURL_VERSION_NUM >= 0x073700
            // Struct CURLINFO_CONTENT_LENGTH_DOWNLOAD_T supported (libcurl >= 7.55.0)
            curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &info->file_size);
        #else
            // Struct CURLINFO_CONTENT_LENGTH_DOWNLOAD_T nor supported (libcurl < 7.55.0)
            double temp_file_size = -1.0;
            curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD, &temp_file_size);
            if (temp_file_size > 0.0) {
                info->file_size = (curl_off_t)temp_file_size;
            }
        #endif
    }
    curl_easy_cleanup(curl);
}


// Whether the server answered successfully with all pcurl needs: the size of the file and support for byte ranges
int server_ready(const ServerInfo *info) {
    return info->http_code >= 200 && info->http_code < 300 && info->file_size > 0 && info->accepts_ranges;
}


// Callback for libcurl to directly write into file (info->fd) using offset (info->offset) using pwrite
size_t write_callback(void *ptr, size_t size, size_t nmemb, void *userdata) {
    WriteInfo *info = (WriteInfo *)userdata;
    size_t total_bytes = size * nmemb;

    ssize_t written = pwrite(info->fd, ptr, total_bytes, info->offset);
    if (written < 0) {
        perror("Error writing with pwrite");
        return 0; // Abort download
    }

    info->offset += written;
    *(info->downloaded_ptr) += written; // Track progress locally
    return written;
}


// Function executed by the monitor thread to display the interactive progress bar
void *progress_monitor(void *arg) {
    MonitorData *mon = (MonitorData *)arg;
    struct timeval last_time, current_time;
    gettimeofday(&last_time, NULL);
    off_t last_downloaded = 0;
    
    while (*(mon->is_running)) {
        usleep(1000000); // 1000ms refresh rate
        
        // Sum progress from all threads safely (dirty reads are fine for UI)
        off_t current_downloaded = 0;
        for (int i = 0; i < mon->num_chunks; i++) {
            current_downloaded += mon->threads[i].downloaded;
        }
        
        gettimeofday(&current_time, NULL);
        double interval = (current_time.tv_sec - last_time.tv_sec) + 
                          (current_time.tv_usec - last_time.tv_usec) / 1000000.0;
        
        if (interval > 0) {
            double speed = (current_downloaded - last_downloaded) / interval;
            double percent = (double)current_downloaded / mon->file_size * 100.0;
            if (percent > 100.0) percent = 100.0; // Clamp
            
            int eta = 0;
            if (speed > 0) {
                eta = (mon->file_size - current_downloaded) / speed;
            }
            int eta_mins = eta / 60;
            int eta_secs = eta % 60;
            
            char speed_str[32];
            format_size((off_t)speed, speed_str, sizeof(speed_str));
            
            // Draw progress bar
            int bar_width = 40;
            int pos = (int)(bar_width * percent / 100.0);
            
            printf("\r[");
            for (int i = 0; i < bar_width; i++) {
                if (i < pos) printf("=");
                else if (i == pos) printf(">");
                else printf(" ");
            }
            printf("] %5.1f%% | %s/s | ETA: %02dm%02ds   ", percent, speed_str, eta_mins, eta_secs);
            fflush(stdout); // Force print to terminal
        }
        
        last_time = current_time;
        last_downloaded = current_downloaded;
    }
    printf("\r[========================================] 100.0%% | Download Finished!                 \n");
    return NULL;
}


// Function executed by each thread to download file chunks and write to output file
void *download_chunk(void *arg) {
    ThreadData *data = (ThreadData *)arg;
    CURL *curl;
    CURLcode res;
    char range_str[64];
    WriteInfo winfo;
    data->success = 0;

    curl = curl_easy_init();
    if (!curl) {
        fprintf(stderr, "[Thread %d] Error initialising libcurl\n", data->thread_id);
        return NULL;
    }

    // Open output file in write-only mode
    winfo.fd = open(data->filename, O_WRONLY);
    if (winfo.fd < 0) {
        perror("Error opening output file inside thread");
        curl_easy_cleanup(curl);
        return NULL;
    }
    winfo.offset = data->start;
    winfo.downloaded_ptr = &data->downloaded; // Link local counter to write_callback

    // Configure range in format "start-end" for curl
    snprintf(range_str, sizeof(range_str), "%ld-%ld", data->start, data->end);

    curl_easy_setopt(curl, CURLOPT_URL, data->url); // URL
    curl_easy_setopt(curl, CURLOPT_USERAGENT, USER_AGENT); // Some servers reject requests without User-Agent
    curl_easy_setopt(curl, CURLOPT_RANGE, range_str); // Range of bytes to download
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback); // Function used to write retrieved bytes
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &winfo); // Structure with the output file info (fd and offset)
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L); // Fail if sever returns HTTP errors (4xx, 5xx)
    
    // Download chunk
    res = curl_easy_perform(curl);

    // Check the request was successful
    long response_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);
    if (res == CURLE_OK && response_code == 206) {
        data->success = 1;
    } else {
        fprintf(stderr, "[Thread %d] Failed with HTTP error %ld. Curl error: %s\n", data->thread_id, response_code, curl_easy_strerror(res));
    }

    close(winfo.fd);
    curl_easy_cleanup(curl);
    return NULL;
}


int main(int argc, char *argv[]) {
    char *url = NULL;
    char *filename = NULL;
    int chunks = 0;
    int silent_mode = 0;
    int allocated_filename = 0;


    // Define long options
    int opt;
    int option_index = 0;
    static struct option long_options[] = {
        {"url",         required_argument, 0, 'u'},
        {"output-file", required_argument, 0, 'o'},
        {"chunks",      required_argument, 0, 'c'},
        {"silent",      no_argument,       0, 's'},
        {"help",        no_argument,       0, 'h'},
        {0, 0, 0, 0}
    };

    // Arguments parsing
    while ((opt = getopt_long(argc, argv, "u:o:c:sh", long_options, &option_index)) != -1) {
        switch (opt) {
            case 'u': url = optarg; break;
            case 'o': filename = optarg; break;
            case 'c': chunks = atoi(optarg); break;
            case 's': silent_mode = 1; break;
            case 'h': print_usage(argv[0]); return 0;
            default: print_usage(argv[0]); return 1;
        }
    }

    // Validate arguments
    if (!url) {
        fprintf(stderr, "Error: Missing mandatory arguments.\n\n");
        print_usage(argv[0]);
        return 1;
    }

    // Check if the user has specified an invalid number of chunks
    if (chunks < 0) {
        fprintf(stderr, "Error: The number or chunks must be positive (chunks = %d).\n", chunks);
        return 1;
    }

    // Filename is not mandatory
    if (!filename) {
        const char *slash = strrchr(url, '/'); // Search last '/''
        if (slash && *(slash + 1) != '\0') {
            const char *file_start = slash + 1;
            const char *question_mark = strchr(file_start, '?'); // Ignore URL paramaters (e.g., ?token=123)
            size_t len = question_mark ? (size_t)(question_mark - file_start) : strlen(file_start);
            filename = malloc(len + 1);
            strncpy(filename, file_start, len);
            filename[len] = '\0';
        } else {
            // Fallback if the URL has an unexpected format
            filename = strdup("pcurl-output"); 
        }
        allocated_filename = 1;
    }

    // Chunks are not mandatory
    if (chunks == 0) {
        long cores = sysconf(_SC_NPROCESSORS_ONLN); // Get logical active threads on Linux
        if (cores < 1) cores = 1; // At least one chunk must be used
        chunks = (int)(cores * 2);
    }

    // Curl initialisation
    curl_global_init(CURL_GLOBAL_ALL);

    // Check that the specified server meets the necessary requirements to allow chunked downloads: first with a HEAD
    // request and, if it is not enough (e.g., the server rejects HEAD requests or does not send Accept-Ranges or
    // Content-Length), asking for the first byte of the file
    ServerInfo info;
    probe_server(url, 0, &info);
    if (!server_ready(&info)) {
        ServerInfo range_info;
        probe_server(url, 1, &range_info);
        if (range_info.http_code != 0 || info.http_code == 0) {
            info = range_info; // The answer to the range request, unless only the HEAD request got an answer
        }
    }

    if (info.http_code == 0) {
        fprintf(stderr, "Error trying to connect to server: %s\n", curl_easy_strerror(info.result));
        return 1;
    }

    if (info.http_code < 200 || info.http_code >= 300) {
        const char *reason = "";
        if (info.http_code == 429) {
            reason = " (Too Many Requests: wait before trying again)";
        } else if (info.http_code >= 300 && info.http_code < 400) {
            reason = " (redirect: pcurl does not follow redirects, use the final URL)";
        }
        fprintf(stderr, "Error: Server answered with HTTP status %ld%s.\n", info.http_code, reason);
        return 1;
    }

    if (info.file_size <= 0) {
        fprintf(stderr, "Error: File size cannot be determined (server doesn't specify a Content-Length field).\n");
        return 1;
    }

    if (!info.accepts_ranges) {
        fprintf(stderr, "Error: Server doesn't support chunked downloads (it doesn't accept byte ranges).\n");
        return 1;
    }

    off_t file_size = (off_t)info.file_size;
    off_t chunk_size = file_size / chunks;

    // Format sizes into human-readable strings
    if (!silent_mode) {
        char human_file_size[32];
        char human_chunk_size[32];
        format_size(file_size, human_file_size, sizeof(human_file_size));
        format_size(chunk_size, human_chunk_size, sizeof(human_chunk_size));
        printf("\n==== pcurl download configuration ====\n");
        printf("  %-15s : %s\n", "URL", url);
        printf("  %-15s : %s\n", "Output file", filename);
        printf("  %-15s : %d\n", "Chunks/Threads", chunks);
        printf("  %-15s : %s (%ld bytes)\n", "File size", human_file_size, file_size);
        printf("  %-15s : %s\n", "Chunk size", human_chunk_size);
        printf("======================================\n\n");
    }

    // Pre-allocate file size on disk
    if (!silent_mode) {
        printf("Pre-allocating disk space and initialising transfer...\n");
    }
    int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        perror("Error creating output file");
        return 1;
    }
    if (ftruncate(fd, file_size) != 0) {
        perror("Error preallocating space on disk for output file");
        close(fd);
        return 1;
    }
    close(fd);

    // Create as many threads as the number of available chunks and launch in parallel
    pthread_t *threads = malloc(sizeof(pthread_t) * chunks);
    ThreadData *thread_data = malloc(sizeof(ThreadData) * chunks);
    for (int i = 0; i < chunks; i++) {
        thread_data[i].url = url;
        thread_data[i].filename = filename;
        thread_data[i].thread_id = i;
        thread_data[i].start = i * chunk_size;
        thread_data[i].downloaded = 0;
        
        // Last chunk is adjusted to the last byte of the output file
        if (i == chunks - 1) {
            thread_data[i].end = file_size - 1;
        } else {
            thread_data[i].end = ((i + 1) * chunk_size) - 1;
        }

        if (pthread_create(&threads[i], NULL, download_chunk, &thread_data[i]) != 0) {
            fprintf(stderr, "Error creating thread %d\n", i);
            return 1;
        }
    }

    // Launch monitor thread to display online progress
    pthread_t monitor_thread;
    int is_running = 1;
    MonitorData mon_data;
    if (!silent_mode) {
        mon_data.threads = thread_data;
        mon_data.num_chunks = chunks;
        mon_data.file_size = file_size;
        mon_data.is_running = &is_running;
        pthread_create(&monitor_thread, NULL, progress_monitor, &mon_data);
    }

    // Wait for the threads to finish
    int global_success = 1;
    for (int i = 0; i < chunks; i++) {
        pthread_join(threads[i], NULL);
        if (thread_data[i].success == 0) {
            global_success = 0; // If a single thread fails, the full download fails (it will be corrupted/incomplete)
        }
    }

    // Stop monitor thread
    if (!silent_mode) {
        is_running = 0; // Flag to stop monitor loop
        pthread_join(monitor_thread, NULL);
    }

    // Verify final result
    if (global_success) {
        if (!silent_mode) {
            printf("Download successfully completed!\n");
        }
    } else {
        fprintf(stderr, "\n[ERROR] One or more chunks has failed, the final output file is incomplete or corrupted.\n");
        fprintf(stderr, "Deleting the residual file for security reasons...\n");
        unlink(filename); // Remove file
    }

    // Free memory
    free(threads);
    free(thread_data);
    curl_global_cleanup();
    if (allocated_filename) {
        free(filename);
    }

    return global_success ? 0 : 1;
}
