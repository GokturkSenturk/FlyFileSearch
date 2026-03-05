#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <mutex>
#include <thread>
#include <atomic>
#include <fstream>

/**
 * @brief Represents a single file or directory record parsed from the MFT.
 */
struct FileRecord {
    std::wstring name;
    DWORDLONG id;
    DWORDLONG parentId;
};

/**
 * @brief Output structure containing fully resolved file paths and metadata.
 */
struct SearchResult {
    std::wstring fullPath;
    unsigned long long sizeBytes;
};

/**
 * @brief Core engine for reading and indexing an NTFS volume via the Master File Table.
 * Implements background USN Journal polling for real-time filesystem updates.
 */
class Scanner {
public:
    /**
     * @brief Initializes the scanner for a specific logical drive.
     * @param driveLetter The target volume letter (e.g., L'C').
     */
    Scanner(wchar_t driveLetter);
    ~Scanner();

    /**
     * @brief Initiates the kernel-level MFT read or loads from the local binary cache.
     * @return True if the volume was successfully indexed and is ready for queries.
     */
    bool ScanVolume();

    /**
     * @brief Executes a thread-safe substring search against the indexed file records.
     * @param query The wide-string search term to match against file names.
     * @return A vector of constructed SearchResult objects containing full paths.
     */
    std::vector<SearchResult> Search(const std::wstring& query);

private:
    HANDLE GetDriveHandle();
    bool QueryUSNJournal(HANDLE hDrive);
    bool ReadMFT(HANDLE hDrive);
    std::wstring ConstructPath(const FileRecord& record);

    /**
     * @brief Background worker thread that polls the USN Journal for filesystem changes.
     */
    void PollingWorker();

    // Disk caching mechanisms for optimized subsequent initializations
    bool LoadCache();
    bool SaveCache();

    DWORDLONG currentJournalId = 0;

    // In-memory file index and relational mapping
    std::vector<FileRecord> fileList;
    std::unordered_map<DWORDLONG, int> idToIndexMap;
    wchar_t currentDrive;

    // Concurrency controls for thread-safe reads and asynchronous updates
    std::mutex dataMutex;
    std::atomic<bool> keepPolling{ false };
    std::thread watchmanThread;
    HANDLE hWatchDir = INVALID_HANDLE_VALUE;
};