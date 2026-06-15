# pcurl — Parallel cURL

`pcurl` is a high-performance command-line tool written in C for accelerating large file downloads over HTTP/HTTPS. It improves download speed by splitting files into byte ranges (`Range: bytes=...`) and downloading them in parallel using a pool of POSIX threads (`pthreads`). Unlike some traditional multi-threaded downloaders that write separate temporary files and merge them afterwards, `pcurl` writes directly into a pre-allocated file using `ftruncate()` and `pwrite()`, avoiding extra disk I/O and data copying. This design reduces disk overhead and improves overall throughput for large transfers.



## 📂 Project Structure

```text
pcurl/
├── .github/
│   └── workflows/
│       └── build.yml        # CI/CD automated build pipeline
├── src/
│   └── pcurl.c              # Core C source code
├── tests/
│   ├── benchmark.sh         # Benchmark test comparing performance against alternative tools
│   └── test_pcurl.sh        # Automated integration tests
├── Makefile                 # Build and installation automation rules
├── README.md                # Project documentation
└── LICENSE                  # Non-commercial license terms
```



## 🛠️ Prerequisites & Installation

### Dependencies

- A C compiler (gcc or clang)
- libcurl development libraries (libcurl4-openssl-dev on Debian/Ubuntu-based systems)
- POSIX threads support (pthread)

### Building and Installing
To build the binary locally with Level 3 compiler optimizations (-O3), clone the repository and run:

```shell
make
```
To install the executable system-wide (defaults to /usr/local/bin):

```shell
sudo make install
```

To clean up build artifacts:

```shell
make clean
```

Usage example: Download Apache Hadoop using twice as many chunks as there are threads available on the system.

```shell
CHUNKS=$(( $(nproc) * 2 ))
pcurl "https://archive.apache.org/dist/hadoop/core/hadoop-2.9.2/hadoop-2.9.2.tar.gz" "hadoop-2.9.2.tar.gz" $CHUNKS
```
