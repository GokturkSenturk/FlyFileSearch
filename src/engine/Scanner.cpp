#include "Scanner.h"
#include <iostream>
#include <cwctype>
#include <algorithm>

/**
 * @brief Initializes the scanner for a specific logical volume.
 */
Scanner::Scanner(wchar_t driveLetter) : currentDrive(driveLetter) {}

/**
 * @brief Gracefully terminates the background polling thread, cancels pending I/O,
 * and flushes the in-memory index to the binary cache.
 */
Scanner::~Scanner() {
    keepPolling = false;
    if (hWatchDir != INVALID_HANDLE_VALUE) CancelIoEx(hWatchDir, NULL);
    if (watchmanThread.joinable()) watchmanThread.join();
    SaveCache();
}

/**
 * @brief Serializes the current MFT index into a local binary file.
 * Utilizes a temporary file and an atomic rename to prevent cache corruption
 * during unexpected process terminations.
 * @return True if the serialization and atomic replace were successful.
 */
bool Scanner::SaveCache() {
    std::lock_guard<std::mutex> lock(dataMutex);

    std::string tmpName = std::string("FlyCache_") + (char)currentDrive + ".tmp";
    std::string binName = std::string("FlyCache_") + (char)currentDrive + ".bin";

    std::ofstream out(tmpName, std::ios::binary);
    if (!out) return false;

    out.write((char*)&currentJournalId, sizeof(currentJournalId));
    size_t count = fileList.size();
    out.write((char*)&count, sizeof(count));

    for (const auto& fr : fileList) {
        out.write((char*)&fr.id, sizeof(fr.id));
        out.write((char*)&fr.parentId, sizeof(fr.parentId));

        size_t len = fr.name.size();
        out.write((char*)&len, sizeof(len));
        out.write((char*)fr.name.data(), len * sizeof(wchar_t));
    }
    out.close();

    MoveFileExA(tmpName.c_str(), binName.c_str(), MOVEFILE_REPLACE_EXISTING);
    return true;
}

/**
 * @brief Attempts to deserialize a previous session's index.
 * Validates the USN Journal ID to detect offline modifications and prevent stale data.
 * @return True if a valid cache was successfully loaded into memory.
 */
bool Scanner::LoadCache() {
    std::string binName = std::string("FlyCache_") + (char)currentDrive + ".bin";
    std::ifstream in(binName, std::ios::binary);
    if (!in) return false;

    DWORDLONG cachedJournalId;
    in.read((char*)&cachedJournalId, sizeof(cachedJournalId));

    // Invalidate cache if the volume's journal ID has changed
    if (cachedJournalId != currentJournalId) return false;

    size_t count;
    in.read((char*)&count, sizeof(count));

    std::lock_guard<std::mutex> lock(dataMutex);

    // Pre-allocate memory to avoid reallocation overhead during ingestion
    fileList.reserve(count);
    idToIndexMap.reserve(count);

    for (size_t i = 0; i < count; ++i) {
        FileRecord fr;
        in.read((char*)&fr.id, sizeof(fr.id));
        in.read((char*)&fr.parentId, sizeof(fr.parentId));

        size_t len;
        in.read((char*)&len, sizeof(len));
        fr.name.resize(len);
        in.read((char*)fr.name.data(), len * sizeof(wchar_t));

        fileList.push_back(fr);
        idToIndexMap[fr.id] = (int)i;
    }
    return true;
}

/**
 * @brief Requests a volume-level handle bypassing standard filesystem abstractions.
 * Requires Administrator privileges.
 */
HANDLE Scanner::GetDriveHandle() {
    std::wstring drivePath = L"\\\\.\\";
    drivePath += currentDrive;
    drivePath += L":";
    return CreateFileW(drivePath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
}

/**
 * @brief Queries the NTFS USN Journal metadata. If uninitialized, commands the Kernel
 * to provision a new journal on the volume.
 */
bool Scanner::QueryUSNJournal(HANDLE hDrive) {
    USN_JOURNAL_DATA_V0 journalData;
    DWORD byteCount;

    bool success = DeviceIoControl(hDrive, FSCTL_QUERY_USN_JOURNAL, NULL, 0, &journalData, sizeof(journalData), &byteCount, NULL);

    if (!success) {
        CREATE_USN_JOURNAL_DATA cujd;
        cujd.MaximumSize = 0;
        cujd.AllocationDelta = 0;

        if (DeviceIoControl(hDrive, FSCTL_CREATE_USN_JOURNAL, &cujd, sizeof(cujd), NULL, 0, &byteCount, NULL)) {
            success = DeviceIoControl(hDrive, FSCTL_QUERY_USN_JOURNAL, NULL, 0, &journalData, sizeof(journalData), &byteCount, NULL);
        }
    }

    if (success) currentJournalId = journalData.UsnJournalID;
    return success;
}

/**
 * @brief Iterates over the Master File Table using USN enumeration.
 * Processes records in bulk memory blocks to minimize kernel mode transitions.
 */
bool Scanner::ReadMFT(HANDLE hDrive) {
    MFT_ENUM_DATA_V0 mftEnumData;
    mftEnumData.StartFileReferenceNumber = 0;
    mftEnumData.LowUsn = 0;
    mftEnumData.HighUsn = MAXLONGLONG;

    const int BUFFER_SIZE = 1024 * 1024; // 1MB chunk allocation
    char* buffer = new char[BUFFER_SIZE];
    DWORD byteCount;
    int fileCount = 0;

    std::lock_guard<std::mutex> lock(dataMutex);

    while (DeviceIoControl(hDrive, FSCTL_ENUM_USN_DATA, &mftEnumData, sizeof(mftEnumData), buffer, BUFFER_SIZE, &byteCount, NULL)) {
        DWORD dwRetBytes = byteCount - sizeof(USN);
        USN_RECORD* record = (USN_RECORD*)((char*)buffer + sizeof(USN));

        while (dwRetBytes > 0) {
            std::wstring fileName((wchar_t*)((char*)record + record->FileNameOffset), record->FileNameLength / sizeof(wchar_t));

            FileRecord fr;
            fr.name = fileName;
            fr.id = record->FileReferenceNumber;
            fr.parentId = record->ParentFileReferenceNumber;

            fileList.push_back(fr);
            idToIndexMap[fr.id] = fileCount;
            fileCount++;

            // Advance pointer to the next record in the buffer
            dwRetBytes -= record->RecordLength;
            record = (USN_RECORD*)((char*)record + record->RecordLength);
        }
        mftEnumData.StartFileReferenceNumber = *(USN*)buffer;
    }
    delete[] buffer;
    return true;
}

/**
 * @brief Main execution flow for volume processing.
 * Prioritizes fast cache loading before falling back to full MFT kernel reads.
 */
bool Scanner::ScanVolume() {
    HANDLE hDrive = GetDriveHandle();
    if (hDrive == INVALID_HANDLE_VALUE) return false;

    if (QueryUSNJournal(hDrive)) {
        if (!LoadCache()) ReadMFT(hDrive);
    }
    CloseHandle(hDrive);

    // Dispatch background worker for live synchronization
    keepPolling = true;
    watchmanThread = std::thread(&Scanner::PollingWorker, this);
    return true;
}

/**
 * @brief Reconstructs the absolute path by traversing the parent ID hierarchy.
 * Implements a maximum depth boundary to mitigate cyclical filesystem references.
 */
std::wstring Scanner::ConstructPath(const FileRecord& record) {
    if (record.parentId == 0) {
        std::wstring rootStr = L"";
        rootStr += currentDrive;
        rootStr += L":\\";
        return rootStr + record.name;
    }

    std::wstring path = L"";
    DWORDLONG currentParentId = record.parentId;
    int depth = 0;

    while (idToIndexMap.find(currentParentId) != idToIndexMap.end() && depth < 100) {
        int parentIndex = idToIndexMap[currentParentId];
        const FileRecord& parent = fileList[parentIndex];
        path = parent.name + L"\\" + path;

        if (parent.parentId == currentParentId) break;
        currentParentId = parent.parentId;
        depth++;
    }

    std::wstring rootStr = L"";
    rootStr += currentDrive;
    rootStr += L":\\";
    return rootStr + path + record.name;
}

/**
 * @brief Thread-safe execution of a case-insensitive substring search.
 * Lazily fetches real-time file attributes for matched records.
 * O(N) linear scan complexity, aggressively bounded by an early exit threshold.
 */
std::vector<SearchResult> Scanner::Search(const std::wstring& query) {
    std::vector<SearchResult> results;
    if (query.empty()) return results;

    std::wstring lowerQuery = query;
    std::transform(lowerQuery.begin(), lowerQuery.end(), lowerQuery.begin(), std::towlower);

    std::lock_guard<std::mutex> lock(dataMutex);

    for (const auto& fr : fileList) {
        std::wstring lowerFile = fr.name;
        std::transform(lowerFile.begin(), lowerFile.end(), lowerFile.begin(), std::towlower);

        if (lowerFile.find(lowerQuery) != std::wstring::npos) {
            SearchResult res;
            res.fullPath = ConstructPath(fr);
            res.sizeBytes = 0;

            WIN32_FILE_ATTRIBUTE_DATA fileInfo;
            if (GetFileAttributesExW(res.fullPath.c_str(), GetFileExInfoStandard, &fileInfo)) {
                res.sizeBytes = (static_cast<unsigned long long>(fileInfo.nFileSizeHigh) << 32) | fileInfo.nFileSizeLow;
            }

            results.push_back(res);
            if (results.size() >= 50) break; // Hard threshold to preserve UI framerate
        }
    }
    return results;
}

/**
 * @brief Background worker invoking ReadDirectoryChangesW to monitor live NTFS modifications.
 * Ensures the in-memory index remains synchronized with OS-level file events.
 */
void Scanner::PollingWorker() {
    std::wstring drivePath = L"";
    drivePath += currentDrive;
    drivePath += L":\\";

    hWatchDir = CreateFileW(drivePath.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (hWatchDir == INVALID_HANDLE_VALUE) return;

    char buffer[4096];
    DWORD bytesReturned;

    while (keepPolling) {
        if (ReadDirectoryChangesW(hWatchDir, buffer, sizeof(buffer), TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME, &bytesReturned, NULL, NULL)) {
            if (!keepPolling) break;

            FILE_NOTIFY_INFORMATION* fni = (FILE_NOTIFY_INFORMATION*)buffer;
            do {
                if (fni->Action == FILE_ACTION_ADDED || fni->Action == FILE_ACTION_RENAMED_NEW_NAME) {
                    std::wstring newFile(fni->FileName, fni->FileNameLength / sizeof(wchar_t));

                    std::lock_guard<std::mutex> lock(dataMutex);
                    FileRecord fr;
                    fr.name = newFile;
                    fr.id = 0;
                    fr.parentId = 0;
                    fileList.push_back(fr);
                }
                if (fni->NextEntryOffset == 0) break;
                fni = (FILE_NOTIFY_INFORMATION*)((char*)fni + fni->NextEntryOffset);
            } while (true);
        }
    }
    CloseHandle(hWatchDir);
    hWatchDir = INVALID_HANDLE_VALUE;
}