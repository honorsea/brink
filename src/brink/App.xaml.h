#pragma once

#include "App.xaml.g.h"
#include <vector>

namespace winrt::brink::implementation
{
    struct App : AppT<App>
    {
        App();
        void OnLaunched(Microsoft::UI::Xaml::LaunchActivatedEventArgs const&);

        static void RegisterWindow(Microsoft::UI::Xaml::Window const& win);
        static void UnregisterWindow(Microsoft::UI::Xaml::Window const& win);

    private:
        void HandleActivationPaths(winrt::Microsoft::Windows::AppLifecycle::AppActivationArguments const& args, bool fallbackToOwnCmdLine);
        winrt::Microsoft::Windows::AppLifecycle::AppInstance m_mainInstance{ nullptr };
        winrt::event_token m_activatedToken{};
        static std::vector<Microsoft::UI::Xaml::Window> s_windows;
    };
}
