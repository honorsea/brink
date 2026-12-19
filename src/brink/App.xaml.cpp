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

using namespace winrt;
using namespace winrt::Microsoft::UI::Xaml;

namespace winrt::brink::implementation
{
    App::App()
    {
        InitializeComponent();

#if defined _DEBUG && !defined DISABLE_XAML_GENERATED_BREAK_ON_UNHANDLED_EXCEPTION
        UnhandledException([](IInspectable const&, UnhandledExceptionEventArgs const& e)
        {
            if (IsDebuggerPresent())
            {
                auto errorMessage = e.Message();
                __debugbreak();
            }
        });
#endif
    }

    void App::OnLaunched(LaunchActivatedEventArgs const&)
    {
        auto mainWindow = make<MainWindow>();
        m_window = mainWindow;
        m_window.Activate();

        auto* impl = get_self<MainWindow>(mainWindow);
        bool openedAny = false;

        // 1. Handle Windows 11 File Type Association activation (double-click / Open With / Default PDF viewer).
        try
        {
            auto actArgs = winrt::Microsoft::Windows::AppLifecycle::AppInstance::GetCurrent().GetActivatedEventArgs();
            if (actArgs && actArgs.Kind() == winrt::Microsoft::Windows::AppLifecycle::ExtendedActivationKind::File)
            {
                if (auto fileArgs = actArgs.Data().try_as<winrt::Windows::ApplicationModel::Activation::IFileActivatedEventArgs>())
                {
                    for (auto const& item : fileArgs.Files())
                    {
                        if (auto sf = item.try_as<winrt::Windows::Storage::IStorageFile>())
                        {
                            std::wstring p = sf.Path().c_str();
                            if (!p.empty())
                            {
                                if (!openedAny) impl->OpenFile(p);
                                else impl->OpenFileInNewTab(p);
                                openedAny = true;
                            }
                        }
                    }
                }
            }
        }
        catch (...)
        {
        }

        // 2. Fallback: command-line PDF paths (e.g. `brink.exe sample.pdf` or Shell Open).
        if (!openedAny)
        {
            int argc = 0;
            LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
            if (argv)
            {
                for (int i = 1; i < argc; ++i)
                {
                    std::wstring arg = argv[i];
                    if (!arg.empty() && arg[0] != L'-')
                    {
                        if (GetFileAttributesW(arg.c_str()) != INVALID_FILE_ATTRIBUTES)
                        {
                            if (!openedAny) impl->OpenFile(arg);
                            else impl->OpenFileInNewTab(arg);
                            openedAny = true;
                        }
                    }
                }
                LocalFree(argv);
            }
        }
    }
}
