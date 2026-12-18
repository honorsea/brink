#include "pch.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"

#if __has_include("XamlMetaDataProvider.g.cpp")
#include "XamlMetaDataProvider.h"
#include "XamlMetaDataProvider.g.cpp"
#endif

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

        // Check command-line args for an initial PDF path (e.g. `winapp run . -- sample.pdf`).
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
                        get_self<MainWindow>(mainWindow)->OpenFile(arg);
                        break;
                    }
                }
            }
            LocalFree(argv);
        }
    }
}
