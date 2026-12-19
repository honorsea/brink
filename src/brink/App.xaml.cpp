#include "pch.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"

#if __has_include("XamlMetaDataProvider.g.cpp")
#include "XamlMetaDataProvider.h"
#include "XamlMetaDataProvider.g.cpp"
#endif

#include <winrt/Microsoft.Windows.AppLifecycle.h>
#include <winrt/Windows.ApplicationModel.Activation.h>
#include <winrt/Windows.Storage.h>
#include <shellapi.h>
#include <thread>

using namespace winrt;
using namespace winrt::Microsoft::UI::Xaml;

namespace winrt::brink::implementation
{

std::vector<Window> App::s_windows;

App::App()
{
    InitializeComponent();
#if defined _DEBUG && !defined DISABLE_XAML_GENERATED_BREAK_ON_UNHANDLED_EXCEPTION
    UnhandledException([](IInspectable const&, UnhandledExceptionEventArgs const& e) {
        if (IsDebuggerPresent()) { auto msg = e.Message(); __debugbreak(); }
    });
#endif
}

void App::RegisterWindow(Window const& win)
{
    s_windows.push_back(win);
}

void App::UnregisterWindow(Window const& win)
{
    std::erase_if(s_windows, [&](Window const& w) { return w == win; });
    if (s_windows.empty())
    {
        try { Application::Current().Exit(); } catch (...) {}
    }
}

std::vector<std::wstring> App::ExtractActivationPaths(winrt::Microsoft::Windows::AppLifecycle::AppActivationArguments const& actArgs, bool fallbackToOwnCmdLine)
{
    std::vector<std::wstring> paths;
    auto pushPath = [&](std::wstring const& p) {
        if (p.size() < 5 || p[0] == L'-') return;
        if (_wcsicmp(p.c_str() + p.size() - 4, L".pdf") != 0) return;
        if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) return;
        paths.push_back(p);
    };

    try
    {
        if (actArgs && actArgs.Kind() == winrt::Microsoft::Windows::AppLifecycle::ExtendedActivationKind::File)
        {
            if (auto fa = actArgs.Data().try_as<winrt::Windows::ApplicationModel::Activation::IFileActivatedEventArgs>())
                for (auto const& item : fa.Files())
                    if (auto sf = item.try_as<winrt::Windows::Storage::IStorageFile>()) pushPath(sf.Path().c_str());
        }
        else if (actArgs && actArgs.Kind() == winrt::Microsoft::Windows::AppLifecycle::ExtendedActivationKind::Launch)
        {
            if (auto la = actArgs.Data().try_as<winrt::Windows::ApplicationModel::Activation::ILaunchActivatedEventArgs>())
            {
                std::wstring argsStr = la.Arguments().c_str();
                if (!argsStr.empty())
                {
                    std::wstring fakeCmd = L"brink.exe " + argsStr;
                    int argc = 0;
                    if (LPWSTR* argv = CommandLineToArgvW(fakeCmd.c_str(), &argc))
                    {
                        for (int i = 1; i < argc; ++i) pushPath(argv[i]);
                        LocalFree(argv);
                    }
                }
            }
        }
    }
    catch (...) {}

    if (paths.empty() && fallbackToOwnCmdLine)
    {
        int argc = 0;
        if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc))
        {
            for (int i = 1; i < argc; ++i) pushPath(argv[i]);
            LocalFree(argv);
        }
    }
    return paths;
}

void App::OpenActivatedPaths(std::vector<std::wstring> const& paths)
{
    if (s_windows.empty()) return;
    auto targetWin = s_windows.front().try_as<winrt::brink::MainWindow>();
    if (!targetWin) return;
    auto* impl = get_self<MainWindow>(targetWin);
    bool openedAny = false;
    for (const auto& p : paths)
    {
        if (!openedAny && !impl->HasOpenDocumentInActiveTab()) impl->OpenFile(p);
        else impl->OpenFileInNewTab(p);
        openedAny = true;
    }
    targetWin.Activate();
    if (HWND hwnd = impl->GetHwnd())
    {
        if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
    }
}

void App::OnLaunched(LaunchActivatedEventArgs const&)
{
    // Single-instance redirection: grant foreground rights to the primary process, run RedirectActivationToAsync().get()
    // on an MTA helper thread, and extract file paths synchronously inside Activated BEFORE the secondary process exits!
    try
    {
        auto actArgs = winrt::Microsoft::Windows::AppLifecycle::AppInstance::GetCurrent().GetActivatedEventArgs();
        auto mainInst = winrt::Microsoft::Windows::AppLifecycle::AppInstance::FindOrRegisterForKey(L"brink.main");
        if (!mainInst.IsCurrent())
        {
            AllowSetForegroundWindow(mainInst.ProcessId());
            std::thread([mainInst, actArgs]() {
                winrt::init_apartment(winrt::apartment_type::multi_threaded);
                try { mainInst.RedirectActivationToAsync(actArgs).get(); } catch (...) {}
            }).join();
            ExitProcess(0);
        }
        m_mainInstance = mainInst;
        m_activatedToken = m_mainInstance.Activated([this](auto const&, winrt::Microsoft::Windows::AppLifecycle::AppActivationArguments const& args) {
            // Must extract IStorageFile paths synchronously before returning (otherwise RedirectActivationToAsync finishes
            // and the secondary process calls ExitProcess(0), invalidating the out-of-proc COM proxy!).
            auto paths = ExtractActivationPaths(args, false);
            if (!s_windows.empty())
            {
                auto dq = s_windows.front().DispatcherQueue();
                if (dq) dq.TryEnqueue([this, paths = std::move(paths)]() { OpenActivatedPaths(paths); });
            }
        });
    }
    catch (...) {}

    auto mainWindow = make<MainWindow>();
    RegisterWindow(mainWindow);
    mainWindow.Activate();

    try
    {
        auto actArgs = winrt::Microsoft::Windows::AppLifecycle::AppInstance::GetCurrent().GetActivatedEventArgs();
        OpenActivatedPaths(ExtractActivationPaths(actArgs, true));
    }
    catch (...)
    {
        OpenActivatedPaths(ExtractActivationPaths(nullptr, true));
    }
}

} // namespace winrt::brink::implementation
