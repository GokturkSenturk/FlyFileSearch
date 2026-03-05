# FlyFileSearch 🪽

A high-performance, native Windows file search engine written in C++. 

FlyFileSearch bypasses the standard, slow Windows API abstractions and communicates directly with the NTFS kernel driver to scrape the Master File Table (MFT). This allows it to index and search millions of files across multiple storage drives in milliseconds, completely outpacing native Windows File Explorer searches.

![App Screenshot](assets/app_screenshot.png) 

## ⚡ Performance & Architecture

* **Kernel-Level MFT Scraping:** Uses `DeviceIoControl` and `FSCTL_ENUM_USN_DATA` to read the raw NTFS Master File Table, pulling millions of file records instantly.
* **Live System Monitoring:** Implements asynchronous USN Journal polling and `ReadDirectoryChangesW` to catch file creations, deletions, and renames in real-time without locking the main thread.
* **Custom Binary Serialization:** Serializes the file index into a custom `.bin` cache on disk, achieving near-instantaneous boot times (0.01s) on subsequent launches.
* **Multi-Threaded Engine:** Dynamically detects all connected NTFS drives and spawns dedicated worker threads for parallel indexing using thread-safe `std::mutex` locks.
* **Hardware-Accelerated UI:** Built on a custom DirectX 11 backend with Dear ImGui, ensuring zero-latency rendering and a buttery-smooth 60FPS interface.

## 🎨 UI & Aesthetic
Moving away from the rigid, mechanical look of traditional database tools, FlyFileSearch features a highly customized, lightweight graphical interface. It utilizes a custom color palette—featuring deep slate backgrounds, crisp white typography, and soft, glowing teal-to-yellow interactive accents—alongside custom rounded geometry and Segoe UI font rendering.

## 🛠️ Built With
* **C++17** 
* **Win32 API** (NTFS Device I/O, File Management, UAC Manifesting)
* **DirectX 11** (Graphics Backend)
* **Dear ImGui** (Immediate Mode GUI)
* **CMake** (Build System)

## 🚀 Getting Started

### Prerequisites
* Windows 10/11 (NTFS formatted drives required)
* Visual Studio with C++ Desktop Development workloads
* CMake (3.10+)

### Building from Source
1. Clone the repository:
   ```cmd
   git clone https://github.com/GokturkSenturk/FlyFileSearch.git
   cd FlyFileSearch
   ```

2. Generate the build files and compile the Release executable:
    ```cmd
    cmake --build . --config Release
    ```

3. Run the executable. (Note: FlyFileSearch strictly requires Administrator privileges to read the raw MFT from the Windows Kernel).