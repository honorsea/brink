#include "pch.h"
#include "MainWindow.xaml.h"
#include "UI/UiHelpers.h"

#include <winrt/Windows.Media.Core.h>
#include <winrt/Windows.Media.Playback.h>
#include <winrt/Windows.Media.SpeechSynthesis.h>

namespace xaml = winrt::Microsoft::UI::Xaml;
namespace ctrl = winrt::Microsoft::UI::Xaml::Controls;
using namespace ::brink::ui;

namespace winrt::brink::implementation
{

void MainWindow::StartReadAloud(uint32_t startPage, uint32_t startCharIdx)
{
    auto s = ActiveSession();
    if (!s || !s->isOpen) return;
    SetBarMode(BarMode::ReadAloud);
    m_readAloudPage = startPage;
    m_readAloudSentenceIdx = 0;
    m_readAloudPlaying = true;
    m_readAloudSentences.clear();
    ReadAloudPlayIcon().Glyph(L"\xE769");
    ReadAloudPlayText().Text(T(Str::Pause));

    if (!s->textPages.contains(startPage))
    {
        ReadAloudStatusText().Text(T(Str::LoadingPage));
        RequestVisiblePageText(startPage);
        return;
    }
    BuildReadAloudSentencesForPage(startPage);
    if (startCharIdx > 0 && !m_readAloudSentences.empty())
    {
        // Pick sentence closest to clicked character
        size_t running = 0;
        for (size_t i = 0; i < m_readAloudSentences.size(); ++i)
        {
            running += m_readAloudSentences[i].text.size();
            if (running >= startCharIdx) { m_readAloudSentenceIdx = i; break; }
        }
    }
    SpeakCurrentReadAloudSentence();
}

void MainWindow::StopReadAloudSpeech()
{
    ++m_readAloudSpeakToken;
    m_readAloudPlaying = false;
    if (m_mediaPlayer) { try { m_mediaPlayer.Pause(); } catch (...) {} }
    if (m_renderer) m_renderer->ClearReadAloudHighlight();
    RequestRender();
}

void MainWindow::BuildReadAloudSentencesForPage(uint32_t pageIndex)
{
    m_readAloudSentences.clear();
    auto s = ActiveSession();
    if (!s || !s->textPages.contains(pageIndex)) return;
    const auto& td = s->textPages[pageIndex];
    if (td.chars.empty()) return;

    ReadSentence cur{}; cur.pageIndex = pageIndex;
    ::brink::PdfRect lineRect{}; bool hasRect = false; uint32_t prevLine = UINT32_MAX;

    auto flushRect = [&]() { if (hasRect) { cur.quads.push_back(::brink::TextQuad::FromRect(lineRect)); hasRect = false; } };
    auto flushSentence = [&]() {
        flushRect();
        if (!cur.text.empty()) m_readAloudSentences.push_back(std::move(cur));
        cur = {}; cur.pageIndex = pageIndex;
    };

    for (size_t i = 0; i < td.chars.size(); ++i)
    {
        const auto& ch = td.chars[i];
        if (prevLine != UINT32_MAX && ch.lineIndex != prevLine)
        {
            flushRect();
            if (!cur.text.empty() && cur.text.back() != ' ') cur.text.push_back(' ');
        }
        prevLine = ch.lineIndex;
        const uint32_t cp = ch.codepoint;
        if (cp <= 0x7F) cur.text.push_back(static_cast<char>(cp));
        else if (cp <= 0x7FF) { cur.text.push_back(char(0xC0 | (cp >> 6))); cur.text.push_back(char(0x80 | (cp & 0x3F))); }
        else if (cp <= 0xFFFF) { cur.text.push_back(char(0xE0 | (cp >> 12))); cur.text.push_back(char(0x80 | ((cp >> 6) & 0x3F))); cur.text.push_back(char(0x80 | (cp & 0x3F))); }

        if (!ch.bbox.Empty())
        {
            if (!hasRect) { lineRect = ch.bbox; hasRect = true; }
            else { lineRect.x0 = std::min(lineRect.x0, ch.bbox.x0); lineRect.y0 = std::min(lineRect.y0, ch.bbox.y0);
                   lineRect.x1 = std::max(lineRect.x1, ch.bbox.x1); lineRect.y1 = std::max(lineRect.y1, ch.bbox.y1); }
        }
        const bool punct = (cp == '.' || cp == '!' || cp == '?');
        if ((punct && cur.text.size() >= 18) || cur.text.size() >= 240) flushSentence();
    }
    flushSentence();
}

void MainWindow::SpeakCurrentReadAloudSentence()
{
    if (m_readAloudSentences.empty())
    {
        AdvanceReadAloudSentence(1);
        return;
    }
    m_readAloudSentenceIdx = std::min(m_readAloudSentenceIdx, m_readAloudSentences.size() - 1);
    const auto& sent = m_readAloudSentences[m_readAloudSentenceIdx];
    ReadAloudStatusText().Text(std::wstring(T(Str::PagePrefix)) + std::to_wstring(m_readAloudPage + 1) + L" \u2022 " +
        std::to_wstring(m_readAloudSentenceIdx + 1) + L"/" + std::to_wstring(m_readAloudSentences.size()));
    m_renderer->SetReadAloudHighlight(sent.pageIndex, sent.quads);
    RequestRender();

    const uint64_t tok = ++m_readAloudSpeakToken;
    SpeakSentenceAsync(tok, sent.text);
}

winrt::Windows::Foundation::IAsyncAction MainWindow::SpeakSentenceAsync(uint64_t token, std::string text)
{
    try
    {
        if (!m_synthesizer) m_synthesizer = winrt::Windows::Media::SpeechSynthesis::SpeechSynthesizer{};
        if (!m_readAloudVoiceId.empty())
        {
            for (auto const& v : winrt::Windows::Media::SpeechSynthesis::SpeechSynthesizer::AllVoices())
                if (v.Id() == m_readAloudVoiceId) { m_synthesizer.Voice(v); break; }
        }
        m_synthesizer.Options().SpeakingRate(m_readAloudRate);

        auto stream = co_await m_synthesizer.SynthesizeTextToStreamAsync(::brink::Utf8ToWide(text));
        if (m_isClosed || token != m_readAloudSpeakToken || !m_readAloudPlaying) co_return;

        if (!m_mediaPlayer)
        {
            m_mediaPlayer = winrt::Windows::Media::Playback::MediaPlayer{};
            auto weak = get_weak();
            m_mediaEndedToken = m_mediaPlayer.MediaEnded([weak, dq = m_dispatcher](auto const&, auto const&) {
                if (dq) dq.TryEnqueue([weak]() {
                    if (auto self = weak.get(); self && !self->m_isClosed && self->m_readAloudPlaying)
                        self->AdvanceReadAloudSentence(1);
                });
            });
        }
        m_mediaPlayer.Source(winrt::Windows::Media::Core::MediaSource::CreateFromStream(stream, stream.ContentType()));
        m_mediaPlayer.Play();
    }
    catch (...) {}
}

void MainWindow::AdvanceReadAloudSentence(int delta)
{
    auto s = ActiveSession();
    if (!s || !s->isOpen) return;
    if (delta > 0)
    {
        if (m_readAloudSentenceIdx + 1 < m_readAloudSentences.size())
        { ++m_readAloudSentenceIdx; SpeakCurrentReadAloudSentence(); return; }
        if (m_readAloudPage + 1 < s->metadata.pageCount)
        { JumpToPage(m_readAloudPage + 1, false, true); StartReadAloud(m_readAloudPage + 1, 0); return; }
        StopReadAloudSpeech();
        ReadAloudPlayIcon().Glyph(L"\xE768"); ReadAloudPlayText().Text(T(Str::Play));
        ReadAloudStatusText().Text(T(Str::Finished));
    }
    else
    {
        if (m_readAloudSentenceIdx > 0) { --m_readAloudSentenceIdx; SpeakCurrentReadAloudSentence(); }
        else if (m_readAloudPage > 0) { JumpToPage(m_readAloudPage - 1, false, true); StartReadAloud(m_readAloudPage - 1, 0); }
    }
}

void MainWindow::OnReadAloudPlayPauseClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    if (m_readAloudPlaying)
    {
        m_readAloudPlaying = false;
        if (m_mediaPlayer) { try { m_mediaPlayer.Pause(); } catch (...) {} }
        ReadAloudPlayIcon().Glyph(L"\xE768"); ReadAloudPlayText().Text(T(Str::Play));
    }
    else
    {
        m_readAloudPlaying = true;
        ReadAloudPlayIcon().Glyph(L"\xE769"); ReadAloudPlayText().Text(T(Str::Pause));
        if (m_mediaPlayer && m_mediaPlayer.Source()) { try { m_mediaPlayer.Play(); } catch (...) {} }
        else SpeakCurrentReadAloudSentence();
    }
}

void MainWindow::OnReadAloudPrevClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { AdvanceReadAloudSentence(-1); }
void MainWindow::OnReadAloudNextClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { AdvanceReadAloudSentence(1); }

void MainWindow::OnOpenVoiceOptionsClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    if (m_activeToolFlyout) { try { m_activeToolFlyout.Hide(); } catch (...) {} }
    ctrl::StackPanel sp; sp.Spacing(10); sp.MinWidth(232);

    ctrl::TextBlock vLbl; vLbl.Text(T(Str::Voice)); vLbl.FontSize(12); vLbl.Opacity(0.85);
    ctrl::ComboBox cb; cb.HorizontalAlignment(xaml::HorizontalAlignment::Stretch);
    auto voices = winrt::Windows::Media::SpeechSynthesis::SpeechSynthesizer::AllVoices();
    int sel = 0;
    for (uint32_t i = 0; i < voices.Size(); ++i)
    {
        auto v = voices.GetAt(i);
        cb.Items().Append(winrt::box_value(v.DisplayName()));
        if (!m_readAloudVoiceId.empty() && v.Id() == m_readAloudVoiceId) sel = static_cast<int>(i);
    }
    if (voices.Size() > 0) cb.SelectedIndex(sel);
    cb.SelectionChanged([this, cb, voices](auto const&, auto const&) {
        const int idx = cb.SelectedIndex();
        if (idx >= 0 && static_cast<uint32_t>(idx) < voices.Size())
        {
            m_readAloudVoiceId = voices.GetAt(static_cast<uint32_t>(idx)).Id().c_str();
            if (m_readAloudPlaying) SpeakCurrentReadAloudSentence();
        }
    });

    ctrl::Grid rateRow;
    SetCols(rateRow, { { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto } });
    ctrl::TextBlock sLbl; sLbl.Text(T(Str::Speed)); sLbl.FontSize(12); sLbl.Opacity(0.85);
    ctrl::TextBlock sVal; wchar_t rbuf[16]{}; std::swprintf(rbuf, std::size(rbuf), L"%.1fx", m_readAloudRate);
    sVal.Text(rbuf); sVal.FontSize(12); sVal.Opacity(0.7);
    ctrl::Grid::SetColumn(sLbl, 0); ctrl::Grid::SetColumn(sVal, 1);
    rateRow.Children().Append(sLbl); rateRow.Children().Append(sVal);

    ctrl::Slider sl; sl.Minimum(0.5); sl.Maximum(2.5); sl.StepFrequency(0.1); sl.Value(m_readAloudRate);
    sl.ValueChanged([this, sVal](auto const&, ctrl::Primitives::RangeBaseValueChangedEventArgs const& e) {
        m_readAloudRate = e.NewValue();
        wchar_t b[16]{}; std::swprintf(b, std::size(b), L"%.1fx", m_readAloudRate); sVal.Text(b);
        if (m_readAloudPlaying) SpeakCurrentReadAloudSentence();
    });

    sp.Children().Append(vLbl); sp.Children().Append(cb); sp.Children().Append(rateRow); sp.Children().Append(sl);
    ctrl::Flyout fl; fl.Placement(ctrl::Primitives::FlyoutPlacementMode::Bottom); fl.Content(sp);
    ApplyThemeToFlyout(fl);
    m_activeToolFlyout = fl;
    fl.ShowAt(ReadAloudVoiceButton());
}

} // namespace winrt::brink::implementation
