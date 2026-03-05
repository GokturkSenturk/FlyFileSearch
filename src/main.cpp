#include <windows.h>
#include <shellapi.h>
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include <d3d11.h>
#include <tchar.h>
#include <iostream>
#include <string>
#include <thread>
#include <mutex>
#include <atomic>
#include <memory> 
#include <shlobj.h>
#include "Scanner.h" 

/**
 * @brief Utility functions for Win32 API string boundary conversions.
 */
std::string WStringToUTF8(const std::wstring& wstr) {
    if (wstr.empty()) return std::string();
    int size_needed = WideCharToMultiByte(CP_UTF8, 0, &wstr[0], (int)wstr.size(), NULL, 0, NULL, NULL);
    std::string strTo(size_needed, 0);
    WideCharToMultiByte(CP_UTF8, 0, &wstr[0], (int)wstr.size(), &strTo[0], size_needed, NULL, NULL);
    return strTo;
}

std::wstring UTF8ToWString(const std::string& str) {
    if (str.empty()) return std::wstring();
    int size_needed = MultiByteToWideChar(CP_UTF8, 0, &str[0], (int)str.size(), NULL, 0);
    std::wstring wstrTo(size_needed, 0);
    MultiByteToWideChar(CP_UTF8, 0, &str[0], (int)str.size(), &wstrTo[0], size_needed);
    return wstrTo;
}

/**
 * @brief Interfaces with Windows COM to generate a desktop shortcut for the current executable.
 */
bool CreateDesktopShortcut() {
    // Initialize COM library
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool coInitCalled = SUCCEEDED(hr);

    // Get the exact path of where this .exe is currently running from
    wchar_t exePath[MAX_PATH];
    GetModuleFileNameW(NULL, exePath, MAX_PATH);

    // Isolate the directory path for the "Start In" property
    std::wstring workDir = exePath;
    size_t lastSlash = workDir.find_last_of(L"\\");
    if (lastSlash != std::wstring::npos) workDir = workDir.substr(0, lastSlash);

    PWSTR desktopPath = NULL;
    bool success = false;

    // Ask Windows where the current user's Desktop is
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, NULL, &desktopPath))) {
        std::wstring shortcutPath = std::wstring(desktopPath) + L"\\FlyFileSearch.lnk";
        CoTaskMemFree(desktopPath);

        IShellLinkW* psl;
        // Create the ShellLink object
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (LPVOID*)&psl))) {
            psl->SetPath(exePath);
            psl->SetWorkingDirectory(workDir.c_str());
            psl->SetDescription(L"FlyFileSearch Engine");

            IPersistFile* ppf;
            // Save the shortcut to the disk
            if (SUCCEEDED(psl->QueryInterface(IID_IPersistFile, (LPVOID*)&ppf))) {
                if (SUCCEEDED(ppf->Save(shortcutPath.c_str(), TRUE))) {
                    success = true;
                }
                ppf->Release();
            }
            psl->Release();
        }
    }

    if (coInitCalled) CoUninitialize();
    return success;
}

// Global synchronization primitives for thread-safe UI updates
std::mutex g_resultsMutex;
std::vector<SearchResult> g_safeResults;

std::mutex g_queryMutex;
std::string g_pendingQuery = "";
std::atomic<bool> g_searchRequested{ false };
std::atomic<bool> g_appRunning{ true };
std::atomic<bool> g_engineReady{ false };

/**
 * @brief Maintains shared pointers to all active volume indexing engines.
 */
std::vector<std::shared_ptr<Scanner>> g_engines;

/**
 * @brief Background dispatcher thread.
 * Dynamically enumerates all logical volumes, initializes NTFS indexing engines,
 * and handles the fan-out/fan-in architecture for asynchronous substring queries.
 */
void SearchWorkerThread() {
    // 1. Dynamic Volume Enumeration
    DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
        if (drives & (1 << i)) {
            wchar_t letter = L'A' + i;
            wchar_t path[4] = { letter, L':', L'\\', L'\0' };
            wchar_t fsName[MAX_PATH];

            // Filter out non-NTFS file systems (e.g., FAT32, exFAT) lacking MFT support
            if (GetVolumeInformationW(path, NULL, 0, NULL, NULL, NULL, fsName, MAX_PATH)) {
                if (wcscmp(fsName, L"NTFS") == 0) {
                    auto engine = std::make_shared<Scanner>(letter);
                    engine->ScanVolume();
                    g_engines.push_back(engine);
                }
            }
        }
    }

    g_engineReady = true;

    // 2. Query Dispatch Loop
    while (g_appRunning) {
        if (g_searchRequested) {
            std::string queryToRun;
            {
                std::lock_guard<std::mutex> lock(g_queryMutex);
                queryToRun = g_pendingQuery;
                g_searchRequested = false;
            }

            std::wstring wideQuery = UTF8ToWString(queryToRun);
            std::vector<SearchResult> masterResults;

            // Execute parallel searches across all mapped logical drives
            for (auto& engine : g_engines) {
                auto newResults = engine->Search(wideQuery);
                masterResults.insert(masterResults.end(), newResults.begin(), newResults.end());
            }

            {
                std::lock_guard<std::mutex> lock(g_resultsMutex);
                g_safeResults = masterResults;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

// Hardware-accelerated rendering contexts
static ID3D11Device* g_pd3dDevice = nullptr;
static ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;
static IDXGISwapChain* g_pSwapChain = nullptr;
static ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;

bool CreateDeviceD3D(HWND hWnd);
void CleanupDeviceD3D();
void CreateRenderTarget();
void CleanupRenderTarget();
LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

/**
 * @brief Application entry point. Initializes the Win32 window, DirectX 11 backend,
 * Immediate Mode GUI, and dispatches the background worker threads.
 */
int main() {
    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, WndProc, 0L, 0L, GetModuleHandle(nullptr), nullptr, nullptr, nullptr, nullptr, L"FlyFileClass", nullptr };
    ::RegisterClassExW(&wc);
    HWND hwnd = ::CreateWindowW(wc.lpszClassName, L"FlyFileSearch", WS_OVERLAPPEDWINDOW, 100, 100, 1000, 700, nullptr, nullptr, wc.hInstance, nullptr);

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    ::ShowWindow(hwnd, SW_SHOWDEFAULT);
    ::UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO(); (void)io;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    // Load native system typography for high-DPI clarity
    io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 18.0f);

    // Initialize custom UI geometry
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 8.0f;
    style.FrameRounding = 6.0f;
    style.GrabRounding = 6.0f;

    // Initialize custom modern color palette (Teal & High-Contrast Accents)
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.10f, 0.17f, 0.17f, 1.00f);
    style.Colors[ImGuiCol_TableRowBg] = ImVec4(0.12f, 0.20f, 0.20f, 1.00f);
    style.Colors[ImGuiCol_TableRowBgAlt] = ImVec4(0.10f, 0.18f, 0.18f, 1.00f);

    style.Colors[ImGuiCol_Header] = ImVec4(0.35f, 0.75f, 0.60f, 0.60f);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.60f, 0.85f, 0.40f, 0.70f);
    style.Colors[ImGuiCol_FrameBg] = ImVec4(0.07f, 0.12f, 0.12f, 1.00f);
    style.Colors[ImGuiCol_FrameBgHovered] = ImVec4(0.15f, 0.25f, 0.25f, 1.00f);

    style.Colors[ImGuiCol_Text] = ImVec4(0.98f, 0.98f, 0.98f, 1.00f);
    style.Colors[ImGuiCol_TextDisabled] = ImVec4(0.50f, 0.65f, 0.60f, 1.00f);

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    std::thread worker(SearchWorkerThread);

    char searchBuffer[256] = "";
    bool done = false;

    // Main Win32 message pump
    while (!done) {
        MSG msg;
        while (::PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            ::TranslateMessage(&msg);
            ::DispatchMessage(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("MainInterface", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse);

        if (!g_engineReady) {
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.0f, 1.0f), "Detecting Drives & Building Cache... Please wait.");
        }
        else {
            ImGui::PushItemWidth(-1.0f - 160.0f);
            if (ImGui::InputTextWithHint("##searchbar", "Type to search all drives...", searchBuffer, IM_ARRAYSIZE(searchBuffer))) {
                std::lock_guard<std::mutex> lock(g_queryMutex);
                g_pendingQuery = searchBuffer;
                g_searchRequested = true;
            }
            ImGui::PopItemWidth();

            ImGui::SameLine();

            if (ImGui::Button("Create Shortcut", ImVec2(150, 0))) {
                CreateDesktopShortcut();
            }
        }

        ImGui::Separator();

        std::vector<SearchResult> displayResults;
        {
            std::lock_guard<std::mutex> lock(g_resultsMutex);
            displayResults = g_safeResults;
        }

        if (ImGui::BeginTable("ResultsTable", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY)) {
            ImGui::TableSetupColumn("File Name", ImGuiTableColumnFlags_WidthStretch, 0.4f);
            ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("Path", ImGuiTableColumnFlags_WidthStretch, 0.6f);
            ImGui::TableHeadersRow();

            for (const auto& res : displayResults) {
                ImGui::TableNextRow();

                size_t lastSlash = res.fullPath.find_last_of(L"\\");
                std::wstring fileName = (lastSlash != std::wstring::npos) ? res.fullPath.substr(lastSlash + 1) : res.fullPath;

                ImGui::TableSetColumnIndex(0);
                ImGui::PushID(WStringToUTF8(res.fullPath).c_str());

                ImGui::Selectable(WStringToUTF8(fileName).c_str(), false, ImGuiSelectableFlags_SpanAllColumns);

                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    ShellExecuteW(nullptr, L"open", res.fullPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                }
                ImGui::PopID();

                ImGui::TableSetColumnIndex(1);
                double sizeMB = res.sizeBytes / (1024.0 * 1024.0);
                ImGui::Text("%.2f MB", sizeMB);

                ImGui::TableSetColumnIndex(2);
                ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "%s", WStringToUTF8(res.fullPath).c_str());
            }
            ImGui::EndTable();
        }
        ImGui::End();

        // Execution of the DX11 Render Pass
        ImGui::Render();
        const float clear_color_with_alpha[4] = { 0.1f, 0.1f, 0.1f, 1.0f };
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear_color_with_alpha);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_pSwapChain->Present(1, 0);
    }

    g_appRunning = false;
    worker.join();

    // Explicitly unallocate engines to force cache serialization prior to UI destruction
    g_engines.clear();

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    ::DestroyWindow(hwnd);
    ::UnregisterClassW(wc.lpszClassName, wc.hInstance);

    return 0;
}

// -----------------------------------------------------------------------------
// DirectX 11 Backend Initialization & Resource Management
// -----------------------------------------------------------------------------

bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT createDeviceFlags = 0;
    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL featureLevelArray[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0, };
    if (D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, createDeviceFlags, featureLevelArray, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext) != S_OK) return false;
    CreateRenderTarget();
    return true;
}

void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

void CreateRenderTarget() {
    ID3D11Texture2D* pBackBuffer;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
    g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
    pBackBuffer->Release();
}

void CleanupRenderTarget() {
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;
    switch (msg) {
    case WM_SIZE: if (g_pd3dDevice != nullptr && wParam != SIZE_MINIMIZED) { CleanupRenderTarget(); g_pSwapChain->ResizeBuffers(0, (UINT)LOWORD(lParam), (UINT)HIWORD(lParam), DXGI_FORMAT_UNKNOWN, 0); CreateRenderTarget(); } return 0;
    case WM_SYSCOMMAND: if ((wParam & 0xfff0) == SC_KEYMENU) return 0; break;
    case WM_DESTROY: ::PostQuitMessage(0); return 0;
    }
    return ::DefWindowProcW(hWnd, msg, wParam, lParam);
}