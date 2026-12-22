#pragma once

#include "AppStateStore.h"

#include <Windows.h>
#include <array>
#include <cstdint>

namespace brink::ui
{

enum class Str : uint16_t
{
    // Toolbar tooltips & labels
    NavigationPaneTip,
    SearchDocumentTip,
    CurrentPageTip,
    OfTotalFormat,
    ZoomOutTip,
    ZoomLevelTip,
    ZoomInTip,
    PageViewTip,
    RotateCwTip,
    OcrTip,
    ReadAloudTip,
    DrawAnnotateTip,
    SaveTip,
    OrganizePagesTip,
    ShareTip,
    MoreOptionsTip,
    SignedBadge,

    // Zoom & Layout menus
    FitToWidth,
    FitToPage,
    ActualSize,
    ContinuousScroll,
    SinglePage,
    TwoPageView,
    ShowCoverSeparately,
    SplitScreen,
    FullScreen,

    // Options menu (Theme, Language, File)
    Theme,
    ThemeSystem,
    ThemeLight,
    ThemeDark,
    InvertPaper,
    Language,
    LangSystem,
    LangEnglish,
    LangTurkish,
    Open,
    Save,
    SaveAs,
    Print,
    DocumentInfo,

    // Markup mode
    SelectPanTip,
    PenTip,
    PenOptionsTip,
    HighlighterTip,
    HighlighterOptionsTip,
    EraserTip,
    EraserOptionsTip,
    StrokeEraser,
    PrecisionEraser,
    EraseAllInkPage,
    EraseAllInkDoc,
    ShapesTip,
    ShapesOptionsTip,
    TextBoxTip,
    StickyNoteTip,
    UndoTip,
    RedoTip,
    DrawWithTouchTip,
    Done,

    // Read Aloud
    PrevSentenceTip,
    Play,
    Pause,
    NextSentenceTip,
    Ready,
    Voice,
    VoiceSpeedTip,
    Close,

    // Flyouts (Pen, Highlighter, Shapes)
    Colors,
    Size,
    SnapToText,
    PressureSensitivity,
    AutoShapeTip,
    Rectangle,
    RoundedRectangle,
    Oval,
    Triangle,
    Line,
    Arrow,
    Outline,
    NoOutline,
    StrokeWidth,
    Fill,
    NoFill,
    FillOpacity,

    // Empty state & Tabs
    DropPdfPrompt,
    OpenPdf,
    Recent,
    NewTab,
    ReopenClosedTab,
    TurnOnVerticalTabs,
    TurnOffVerticalTabs,
    OpenInSplitScreen,
    CloseSplitScreen,
    MoveTabNewWindow,
    CloseTab,
    ClosePane,

    // Canvas context menu
    CopyLink,
    Copy,
    CopyPlainText,
    Highlight,
    SearchInDocument,
    ReadAloudFromHere,
    AddTextBox,
    AddStickyNote,
    RotateClockwise,
    ZoomIn,
    ZoomOut,

    // Sidebar
    TabTabs,
    TabContents,
    TabPages,
    TabSearch,
    TabNotes,
    PlusNewTab,
    NoToc,
    SearchPlaceholder,
    MatchCase,
    NoNotesYet,

    // FreeText & StickyNote overlays
    DragToMove,
    DragToResizeWidth,
    DecreaseFontSize,
    IncreaseFontSize,
    Bold,
    Italic,
    DeleteTextBox,
    TypeTextPlaceholder,
    StickyNoteTitle,
    DeleteNote,
    TypeNotePlaceholder,

    // Dialogs (Unsaved changes)
    SaveChangesTitle,
    SaveChangesSinglePrefix,
    SaveChangesSingleSuffix,
    SaveChangesMultiPrefix,
    SaveChangesMultiSuffix,
    SaveAll,
    DontSave,
    Cancel,

    // Split screen
    SplitViewTitle,
    OpenAnotherPdf,
    SyncScrollTip,

    // Organize Pages
    OrganizePagesTitle,
    MoveLeftTip,
    MoveRightTip,
    RotateLeft90Tip,
    RotateRight90Tip,
    DuplicateSelectedTip,
    DeleteSelectedTip,
    BlankPage,
    MergeEllipsis,
    ExtractEllipsis,
    SelectAll,

    // OCR overlay
    RecognizingPagePrefix,
    OcrNoLangPack,
    OcrFailed,
    OcrRenderFailed,
    OcrNoTextFound,
    OcrLinesDetectedSuffix,
    OcrLinesSelectedSuffix,
    OcrClickToSelect,
    CopyAllText,
    CopySelected,
    OcrCopiedAll,
    OcrCopiedSelected,
    OcrSelectFirst,
    CloseOcrTip,

    // Search & Notes & Tabs
    ClearSearchTip,
    PreviousMatchTip,
    NextMatchTip,
    MatchesScanningSuffix,
    NoMatches,
    PagePrefix,
    PageSingularSuffix,
    PagesPluralSuffix,
    SelectedSuffix,
    DeleteTip,
    EmptyTab,
    PdfDocument,
    JustNow,
    MinAgoSuffix,
    HourAgoSuffix,
    DayAgoSuffix,
    MonthAgoSuffix,

    // Read Aloud extra
    LoadingPage,
    Finished,
    Speed,

    // Sticky Note extra
    SaveNoteTip,

    // Document Info & Signed PDF dialogs
    SignedPdfTitle,
    SignedPdfMessage,
    SaveACopy,
    PropFile,
    PropPath,
    PropPages,
    PropSize,
    PropPageSize,
    PropFormat,
    PropTitle,
    PropAuthor,
    PropCreator,
    PropProducer,
    PropSignatures,
    DigitallySigned,

    // v0.1.9.5 additions
    MultiPageView,
    MultiPageDialogTitle,
    MultiPageCountPrompt,
    Apply,
    SplitHorizontalTip,
    SplitVerticalTip,
    HorizontalSplit,
    DeleteShape,
    DeleteStroke,
    RotatePageCardTip,
    DuplicatePageCardTip,
    DeletePageCardTip,
    OcrRecognizingViewport,
    OcrNoTextInView,
    PrintScale,
    PrintFitToPage,
    PrintActualSize,

    Count
};

class L10n
{
public:
    static void SetLanguage(::brink::AppLanguage lang) noexcept
    {
        s_pref = lang;
        if (lang == ::brink::AppLanguage::Turkish) s_isTurkish = true;
        else if (lang == ::brink::AppLanguage::English) s_isTurkish = false;
        else
        {
            const LANGID lid = GetUserDefaultUILanguage();
            s_isTurkish = (PRIMARYLANGID(lid) == LANG_TURKISH);
        }
    }

    static ::brink::AppLanguage Preference() noexcept { return s_pref; }
    static bool IsTurkish() noexcept { return s_isTurkish; }

    static const wchar_t* T(Str id) noexcept
    {
        const size_t idx = static_cast<size_t>(id);
        if (idx >= static_cast<size_t>(Str::Count)) return L"";
        return s_isTurkish ? kTr[idx] : kEn[idx];
    }

private:
    inline static ::brink::AppLanguage s_pref = ::brink::AppLanguage::System;
    inline static bool s_isTurkish = false;

    static constexpr std::array<const wchar_t*, static_cast<size_t>(Str::Count)> kEn = {{
        // Toolbar tooltips & labels
        L"Navigation pane (Ctrl+B)",
        L"Search document (Ctrl+F)",
        L"Current page (press Enter to jump)",
        L"of ",
        L"Zoom out (Ctrl+-)",
        L"Zoom level",
        L"Zoom in (Ctrl++)",
        L"Page view",
        L"Rotate clockwise",
        L"Text actions (OCR)",
        L"Read aloud",
        L"Draw & annotate (P)",
        L"Save (Ctrl+S)",
        L"Organize pages (Ctrl+Shift+O)",
        L"Share",
        L"More options",
        L"Signed",

        // Zoom & Layout menus
        L"Fit to width",
        L"Fit to page",
        L"Actual size",
        L"Continuous scroll",
        L"Single page",
        L"Two-page view",
        L"Show cover page separately",
        L"Split screen",
        L"Full screen",

        // Options menu
        L"Theme",
        L"System",
        L"Light",
        L"Dark",
        L"Invert",
        L"Language",
        L"System",
        L"English",
        L"T\u00FCrk\u00E7e",
        L"Open",
        L"Save",
        L"Save as\u2026",
        L"Print",
        L"Document info",

        // Markup mode
        L"Select & pan (Esc)",
        L"Pen (P)",
        L"Pen color & size",
        L"Highlighter (H)",
        L"Highlighter color & size",
        L"Eraser (E)",
        L"Eraser options",
        L"Stroke eraser",
        L"Precision eraser",
        L"Erase all ink on page",
        L"Erase all ink in document",
        L"Shapes (S)",
        L"Shape options",
        L"Text box (T)",
        L"Sticky note (N)",
        L"Undo (Ctrl+Z)",
        L"Redo (Ctrl+Y)",
        L"Draw with touch",
        L"Done",

        // Read Aloud
        L"Previous sentence",
        L"Play",
        L"Pause",
        L"Next sentence",
        L"Ready",
        L"Voice",
        L"Voice & speed",
        L"Close",

        // Flyouts
        L"Colors",
        L"Size",
        L"Snap to text",
        L"Pressure sensitivity",
        L"Auto-shape",
        L"Rectangle",
        L"Rounded rectangle",
        L"Oval",
        L"Triangle",
        L"Line",
        L"Arrow",
        L"Outline",
        L"No outline",
        L"Stroke width",
        L"Fill",
        L"No fill",
        L"Fill opacity",

        // Empty state & Tabs
        L"Drop a PDF here or open a file",
        L"Open PDF",
        L"Recent",
        L"New Tab",
        L"Reopen closed tab",
        L"Turn on vertical tabs",
        L"Turn off vertical tabs",
        L"Open in split screen",
        L"Close split screen",
        L"Move tab to new window",
        L"Close tab",
        L"Close pane",

        // Canvas context menu
        L"Copy link",
        L"Copy",
        L"Copy as plain text",
        L"Highlight",
        L"Search in document",
        L"Read aloud from here",
        L"Add text box",
        L"Add sticky note",
        L"Rotate clockwise",
        L"Zoom in",
        L"Zoom out",

        // Sidebar
        L"Tabs",
        L"Contents",
        L"Pages",
        L"Search",
        L"Notes",
        L"+ New tab",
        L"No table of contents",
        L"Search in document\u2026",
        L"Match case",
        L"No notes or markup yet",

        // FreeText & StickyNote overlays
        L"Drag to move",
        L"Drag to resize width",
        L"Decrease font size",
        L"Increase font size",
        L"Bold",
        L"Italic",
        L"Delete text box",
        L"Type text\u2026",
        L"Sticky note",
        L"Delete note",
        L"Write a note\u2026",

        // Dialogs
        L"Save changes?",
        L"Save changes to \"",
        L"\" before closing?",
        L"You have ",
        L" unsaved documents. Save all changes before closing?",
        L"Save all",
        L"Don't save",
        L"Cancel",

        // Split screen
        L"Split view",
        L"Open another PDF\u2026",
        L"Sync scroll with primary pane",

        // Organize Pages
        L"Organize Pages",
        L"Move left",
        L"Move right",
        L"Rotate left 90\u00B0",
        L"Rotate right 90\u00B0",
        L"Duplicate selected",
        L"Delete selected",
        L"Blank",
        L"Merge\u2026",
        L"Extract\u2026",
        L"Select all",

        // OCR overlay
        L"Recognizing text on page ",
        L"No Windows OCR language pack installed.",
        L"Windows OCR failed on this page.",
        L"Could not render page for OCR.",
        L"No text found on this page",
        L" lines detected",
        L" line(s) selected",
        L"Select lines or Copy all",
        L"Copy all text",
        L"Copy selected",
        L"Copied all text to clipboard!",
        L"Copied selected text!",
        L"Select one or more lines first",
        L"Close OCR (Esc)",

        // Search & Notes & Tabs
        L"Clear search",
        L"Previous match",
        L"Next match",
        L" matches (scanning\u2026)",
        L"No matches",
        L"Page ",
        L" page",
        L" pages",
        L" selected",
        L"Delete",
        L"Empty tab",
        L"PDF Document",
        L"Just now",
        L"m ago",
        L"h ago",
        L"d ago",
        L"mo ago",

        // Read Aloud extra
        L"Loading page\u2026",
        L"Finished",
        L"Speed",

        // Sticky Note extra
        L"Save note",

        // Document Info & Signed PDF dialogs
        L"Signed PDF",
        L"Saving directly over this PDF may invalidate its digital signature. Save a copy instead?",
        L"Save a copy",
        L"File",
        L"Path",
        L"Pages",
        L"Size",
        L"Page size",
        L"Format",
        L"Title",
        L"Author",
        L"Creator",
        L"Producer",
        L"Signatures",
        L"Digitally signed",

        // v0.1.9.5 additions
        L"Multi-page view\u2026",
        L"Multi-page view",
        L"Pages displayed at once (2\u201316)",
        L"Apply",
        L"Switch to top/bottom split",
        L"Switch to side-by-side split",
        L"Horizontal split",
        L"Delete shape",
        L"Delete stroke",
        L"Rotate 90\u00B0 clockwise",
        L"Duplicate page",
        L"Delete page",
        L"Recognizing visible text\u2026",
        L"No text found in view",
        L"Scale",
        L"Fit to page",
        L"Actual size (100%)"
    }};

    static constexpr std::array<const wchar_t*, static_cast<size_t>(Str::Count)> kTr = {{
        // Toolbar tooltips & labels
        L"Gezinti b\u00F6lmesi (Ctrl+B)",
        L"Belgede ara (Ctrl+F)",
        L"Ge\u00E7erli sayfa (gitmek i\u00E7in Enter)",
        L"/ ",
        L"Uzakla\u015Ft\u0131r (Ctrl+-)",
        L"Yak\u0131nla\u015Ft\u0131rma d\u00FCzeyi",
        L"Yak\u0131nla\u015Ft\u0131r (Ctrl++)",
        L"Sayfa g\u00F6r\u00FCn\u00FCm\u00FC",
        L"Saat y\u00F6n\u00FCnde d\u00F6nd\u00FCr",
        L"Metin eylemleri (OCR)",
        L"Sesli oku",
        L"\u00C7iz ve i\u015Faretle (P)",
        L"Kaydet (Ctrl+S)",
        L"Sayfalar\u0131 d\u00FCzenle (Ctrl+Shift+O)",
        L"Payla\u015F",
        L"Di\u011Fer se\u00E7enekler",
        L"\u0130mzal\u0131",

        // Zoom & Layout menus
        L"Geni\u015Fli\u011Fe s\u0131\u011Fd\u0131r",
        L"Sayfaya s\u0131\u011Fd\u0131r",
        L"Ger\u00E7ek boyut",
        L"S\u00FCrekli kayd\u0131rma",
        L"Tek sayfa",
        L"\u0130ki sayfa g\u00F6r\u00FCn\u00FCm\u00FC",
        L"Kapak sayfas\u0131n\u0131 ayr\u0131 g\u00F6ster",
        L"B\u00F6l\u00FCnm\u00FC\u015F ekran",
        L"Tam ekran",

        // Options menu
        L"Tema",
        L"Sistem",
        L"A\u00E7\u0131k",
        L"Koyu",
        L"Sayfay\u0131 ters \u00E7evir",
        L"Dil",
        L"Sistem",
        L"English",
        L"T\u00FCrk\u00E7e",
        L"A\u00E7",
        L"Kaydet",
        L"Farkl\u0131 kaydet\u2026",
        L"Yazd\u0131r",
        L"Belge bilgisi",

        // Markup mode
        L"Se\u00E7 ve kayd\u0131r (Esc)",
        L"Kalem (P)",
        L"Kalem rengi ve boyutu",
        L"Vurgulay\u0131c\u0131 (H)",
        L"Vurgulay\u0131c\u0131 rengi ve boyutu",
        L"Silgi (E)",
        L"Silgi se\u00E7enekleri",
        L"\u00C7izgi silgisi",
        L"Hassas silgi",
        L"Sayfadaki t\u00FCm m\u00FCrekkebi sil",
        L"Belgedeki t\u00FCm m\u00FCrekkebi sil",
        L"\u015Eekiller (S)",
        L"\u015Eekil se\u00E7enekleri",
        L"Metin kutusu (T)",
        L"Yap\u0131\u015Fkan not (N)",
        L"Geri al (Ctrl+Z)",
        L"Yinele (Ctrl+Y)",
        L"Dokunarak \u00E7iz",
        L"Bitti",

        // Read Aloud
        L"\u00D6nceki c\u00FCmle",
        L"Oynat",
        L"Duraklat",
        L"Sonraki c\u00FCmle",
        L"Haz\u0131r",
        L"Ses",
        L"Ses ve h\u0131z",
        L"Kapat",

        // Flyouts
        L"Renkler",
        L"Boyut",
        L"Metne hizala",
        L"Bas\u0131n\u00E7 hassasiyeti",
        L"Otomatik \u015Fekil",
        L"Dikd\u00F6rtgen",
        L"Yuvarlat\u0131lm\u0131\u015F dikd\u00F6rtgen",
        L"Oval",
        L"\u00DC\u00E7gen",
        L"\u00C7izgi",
        L"Ok",
        L"Anahat",
        L"Anahat yok",
        L"\u00C7izgi kal\u0131nl\u0131\u011F\u0131",
        L"Dolgu",
        L"Dolgu yok",
        L"Dolgu opakl\u0131\u011F\u0131",

        // Empty state & Tabs
        L"Buraya bir PDF b\u0131rak\u0131n veya dosya a\u00E7\u0131n",
        L"PDF A\u00E7",
        L"Son kullan\u0131lanlar",
        L"Yeni Sekme",
        L"Kapat\u0131lan sekmeyi yeniden a\u00E7",
        L"Dikey sekmeleri a\u00E7",
        L"Dikey sekmeleri kapat",
        L"B\u00F6l\u00FCnm\u00FC\u015F ekranda a\u00E7",
        L"B\u00F6l\u00FCnm\u00FC\u015F ekran\u0131 kapat",
        L"Sekmeyi yeni pencereye ta\u015F\u0131",
        L"Sekmeyi kapat",
        L"B\u00F6lmeyi kapat",

        // Canvas context menu
        L"Ba\u011Flant\u0131y\u0131 kopyala",
        L"Kopyala",
        L"D\u00FCz metin olarak kopyala",
        L"Vurgula",
        L"Belgede ara",
        L"Buradan sesli oku",
        L"Metin kutusu ekle",
        L"Yap\u0131\u015Fkan not ekle",
        L"Saat y\u00F6n\u00FCnde d\u00F6nd\u00FCr",
        L"Yak\u0131nla\u015Ft\u0131r",
        L"Uzakla\u015Ft\u0131r",

        // Sidebar
        L"Sekmeler",
        L"\u0130\u00E7indekiler",
        L"Sayfalar",
        L"Ara",
        L"Notlar",
        L"+ Yeni sekme",
        L"\u0130\u00E7indekiler tablosu yok",
        L"Belgede ara\u2026",
        L"B\u00FCy\u00FCk/k\u00FC\u00E7\u00FCk harf duyarl\u0131",
        L"Hen\u00FCz not veya i\u015Faretleme yok",

        // FreeText & StickyNote overlays
        L"Ta\u015F\u0131mak i\u00E7in s\u00FCr\u00FCkleyin",
        L"Geni\u015Fli\u011Fi ayarlamak i\u00E7in s\u00FCr\u00FCkleyin",
        L"Yaz\u0131 tipini k\u00FC\u00E7\u00FClt",
        L"Yaz\u0131 tipini b\u00FCy\u00FCt",
        L"Kal\u0131n",
        L"\u0130talik",
        L"Metin kutusunu sil",
        L"Metin yaz\u0131n\u2026",
        L"Yap\u0131\u015Fkan not",
        L"Notu sil",
        L"Bir not yaz\u0131n\u2026",

        // Dialogs
        L"De\u011Fi\u015Fiklikler kaydedilsin mi?",
        L"Kapatmadan \u00F6nce \"",
        L"\" belgesindeki de\u011Fi\u015Fiklikler kaydedilsin mi?",
        L"Kaydedilmemi\u015F ",
        L" belgeniz var. Kapatmadan \u00F6nce t\u00FCm de\u011Fi\u015Fiklikler kaydedilsin mi?",
        L"T\u00FCm\u00FCn\u00FC kaydet",
        L"Kaydetme",
        L"\u0130ptal",

        // Split screen
        L"B\u00F6l\u00FCnm\u00FC\u015F g\u00F6r\u00FCn\u00FCm",
        L"Ba\u015Fka bir PDF a\u00E7\u2026",
        L"Kayd\u0131rmay\u0131 ana b\u00F6lmeyle e\u015Fitle",

        // Organize Pages
        L"Sayfalar\u0131 D\u00FCzenle",
        L"Sola ta\u015F\u0131",
        L"Sa\u011Fa ta\u015F\u0131",
        L"Sola 90\u00B0 d\u00F6nd\u00FCr",
        L"Sa\u011Fa 90\u00B0 d\u00F6nd\u00FCr",
        L"Se\u00E7ilenleri \u00E7o\u011Falt",
        L"Se\u00E7ilenleri sil",
        L"Bo\u015F sayfa",
        L"Birle\u015Ftir\u2026",
        L"D\u0131\u015Far\u0131 Aktar\u2026",
        L"T\u00FCm\u00FCn\u00FC se\u00E7",

        // OCR overlay
        L"Sayfa metni tan\u0131n\u0131yor: ",
        L"Windows OCR dil paketi y\u00FCkl\u00FC de\u011Fil.",
        L"Bu sayfada Windows OCR ba\u015Far\u0131s\u0131z oldu.",
        L"OCR i\u00E7in sayfa olu\u015Fturulamad\u0131.",
        L"Bu sayfada metin bulunamad\u0131",
        L" sat\u0131r alg\u0131land\u0131",
        L" sat\u0131r se\u00E7ildi",
        L"Sat\u0131r se\u00E7in veya t\u00FCm\u00FCn\u00FC kopyalay\u0131n",
        L"T\u00FCm metni kopyala",
        L"Se\u00E7ileni kopyala",
        L"T\u00FCm metin panoya kopyaland\u0131!",
        L"Se\u00E7ilen metin kopyaland\u0131!",
        L"\u00D6nce bir veya daha fazla sat\u0131r se\u00E7in",
        L"OCR'yi kapat (Esc)",

        // Search & Notes & Tabs
        L"Aramay\u0131 temizle",
        L"\u00D6nceki e\u015Fle\u015Fme",
        L"Sonraki e\u015Fle\u015Fme",
        L" e\u015Fle\u015Fme (taran\u0131yor\u2026)",
        L"E\u015Fle\u015Fme yok",
        L"Sayfa ",
        L" sayfa",
        L" sayfa",
        L" se\u00E7ili",
        L"Sil",
        L"Bo\u015F sekme",
        L"PDF Belgesi",
        L"\u015Eimdi",
        L" dk \u00F6nce",
        L" sa \u00F6nce",
        L" g\u00FCn \u00F6nce",
        L" ay \u00F6nce",

        // Read Aloud extra
        L"Sayfa y\u00FCkleniyor\u2026",
        L"Tamamland\u0131",
        L"H\u0131z",

        // Sticky Note extra
        L"Notu kaydet",

        // Document Info & Signed PDF dialogs
        L"\u0130mzal\u0131 PDF",
        L"Bu PDF'nin do\u011Frudan \u00FCzerine kaydetmek dijital imzas\u0131n\u0131 ge\u00E7ersiz k\u0131labilir. Bunun yerine bir kopya kaydedilsin mi?",
        L"Kopya kaydet",
        L"Dosya",
        L"Konum",
        L"Sayfa say\u0131s\u0131",
        L"Boyut",
        L"Sayfa boyutu",
        L"Bi\u00E7im",
        L"Ba\u015Fl\u0131k",
        L"Yazar",
        L"Olu\u015Fturan",
        L"\u00DCretici",
        L"\u0130mzalar",
        L"Dijital imzal\u0131",

        // v0.1.9.5 additions
        L"\u00C7oklu sayfa g\u00F6r\u00FCn\u00FCm\u00FC\u2026",
        L"\u00C7oklu sayfa g\u00F6r\u00FCn\u00FCm\u00FC",
        L"Ayn\u0131 anda g\u00F6sterilecek sayfa say\u0131s\u0131 (2\u201316)",
        L"Uygula",
        L"Yatay b\u00F6lmeye ge\u00E7 (\u00FCst/alt)",
        L"Dikey b\u00F6lmeye ge\u00E7 (yan yana)",
        L"Yatay b\u00F6lme",
        L"\u015Eekli sil",
        L"\u00C7izgiyi sil",
        L"Sa\u011Fa 90\u00B0 d\u00F6nd\u00FCr",
        L"Sayfay\u0131 \u00E7o\u011Falt",
        L"Sayfay\u0131 sil",
        L"G\u00F6r\u00FCn\u00FCr metin tan\u0131n\u0131yor\u2026",
        L"G\u00F6r\u00FCn\u00FCmde metin bulunamad\u0131",
        L"\u00D6l\u00E7ek",
        L"Sayfaya s\u0131\u011Fd\u0131r",
        L"Ger\u00E7ek boyut (%100)"
    }};
};

inline const wchar_t* T(Str id) noexcept { return L10n::T(id); }

} // namespace brink::ui
