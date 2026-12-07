// /////////////////////////////////////////////////////////////////////////////
// Name:        src/ui/message_card.cpp
// Purpose:     Fluent 2 rounded message bubble implementation with anti-aliased
//              wxGraphicsContext painting and auto-sizing HTML body
// Author:      Wanjare S. <samuelwanjare@protonmail.com>
// Created:     2026-12-07
// Copyright:   (c) 2026 Magpiny. All rights reserved.
// Licence:     GPL-3.0-or-later
// /////////////////////////////////////////////////////////////////////////////

// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui/message_card.hpp"

#include <algorithm>
#include <charconv>
#include <memory>
#include <new>
#include <utility>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/dcbuffer.h>
#include <wx/file.h>
#include <wx/filedlg.h>
#include <wx/graphics.h>
#include <wx/html/htmlcell.h>
#include <wx/notifmsg.h>
#include <wx/sizer.h>
#include <wx/utils.h>

#include "common/constants.hpp"

namespace malama::ui {

namespace {

constexpr double bubble_corner_radius = 12.0;
constexpr int bubble_padding_h = 14;
constexpr int bubble_padding_v = 10;
constexpr int row_margin_h = 16;
constexpr int row_margin_v = 6;
constexpr int min_html_height = 24;

[[nodiscard]] auto to_wx(std::string_view sv) -> wxString {
    return wxString::FromUTF8(sv.data(), sv.size());
}

[[nodiscard]] auto shift_color(const wxColour &base, int dr, int dg, int db) noexcept -> wxColour {
    const auto clamp_u8 = [](int v) -> unsigned char {
        return static_cast<unsigned char>(std::clamp(v, 0, 255));
    };
    return wxColour(clamp_u8(static_cast<int>(base.Red()) + dr),
                    clamp_u8(static_cast<int>(base.Green()) + dg),
                    clamp_u8(static_cast<int>(base.Blue()) + db));
}

struct BubblePalette final {
    wxColour m_fill;
    wxColour m_border;
};

/// Derives harmonious Fluent 2 bubble surfaces directly from the active chat canvas color
/// so bubbles always blend cleanly with any user-chosen background without color clashing.
[[nodiscard]] auto derive_bubble_palette(core::MessageRole role,
                                         const wxColour &canvas_bg) noexcept -> BubblePalette {
    const bool is_dark =
        (static_cast<int>(canvas_bg.Red()) + static_cast<int>(canvas_bg.Green()) +
         static_cast<int>(canvas_bg.Blue())) < 384;
    if (role == core::MessageRole::User) {
        return is_dark ? BubblePalette{shift_color(canvas_bg, 10, 18, 32),
                                       shift_color(canvas_bg, 26, 40, 62)}
                       : BubblePalette{shift_color(canvas_bg, -24, -14, 0),
                                       shift_color(canvas_bg, -44, -28, -8)};
    }
    if (role == core::MessageRole::System) {
        return is_dark ? BubblePalette{shift_color(canvas_bg, 6, 7, 10),
                                       shift_color(canvas_bg, 20, 22, 28)}
                       : BubblePalette{shift_color(canvas_bg, -8, -8, -6),
                                       shift_color(canvas_bg, -22, -22, -18)};
    }
    // Assistant (Malama) elevated Fluent 2 card
    return is_dark ? BubblePalette{shift_color(canvas_bg, 9, 10, 13),
                                   shift_color(canvas_bg, 24, 26, 33)}
                   : BubblePalette{shift_color(canvas_bg, -10, -10, -8),
                                   shift_color(canvas_bg, -26, -26, -22)};
}

}  // namespace

/// Custom double-buffered Fluent 2 rounded container panel with subtle 1px hairline border.
class RoundedBubblePanel final : public wxPanel {
   public:
    RoundedBubblePanel(wxWindow *parent_ptr, wxColour canvas_bg, wxColour fill_color,
                       wxColour border_color)
        : wxPanel(parent_ptr, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE),
          m_canvas_bg(std::move(canvas_bg)),
          m_fill_color(std::move(fill_color)),
          m_border_color(std::move(border_color)) {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetBackgroundColour(m_fill_color);
        Bind(wxEVT_PAINT, &RoundedBubblePanel::on_paint, this);
    }

    void set_colors(const wxColour &canvas_bg, const wxColour &fill_color,
                    const wxColour &border_color) noexcept {
        m_canvas_bg = canvas_bg;
        m_fill_color = fill_color;
        m_border_color = border_color;
        SetBackgroundColour(m_fill_color);
        Refresh(false);
    }

   private:
    void on_paint(wxPaintEvent &WXUNUSED(event)) noexcept {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(m_canvas_bg));
        dc.Clear();

        const wxSize sz = GetClientSize();
        if (sz.GetWidth() <= 2 || sz.GetHeight() <= 2) {
            return;
        }

        auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::Create(dc));
        if (gc == nullptr) {
            return;
        }

        const double w = static_cast<double>(sz.GetWidth()) - 1.0;
        const double h = static_cast<double>(sz.GetHeight()) - 1.0;
        gc->SetBrush(wxBrush(m_fill_color));
        gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(m_border_color, 1.0)));
        gc->DrawRoundedRectangle(0.5, 0.5, w, h, bubble_corner_radius);
    }

    wxColour m_canvas_bg;
    wxColour m_fill_color;
    wxColour m_border_color;
};

MessageCard::MessageCard(wxWindow *parent_ptr, core::MessageRole role, std::string message_id,
                         std::string initial_markdown, bool is_starred,
                         const config::AppearanceConfig &theme, int viewport_width,
                         std::function<void(const std::string &)> on_toggle_star,
                         std::function<void(int)> on_zoom_delta,
                         std::function<void(wxMouseEvent &)> on_wheel_forward)
    : wxPanel(parent_ptr, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE),
      m_role(role),
      m_message_id(std::move(message_id)),
      m_raw_markdown(std::move(initial_markdown)),
      m_is_starred(is_starred),
      m_viewport_width(std::max(360, viewport_width)),
      m_theme(theme),
      m_pipeline(theme),
      m_on_toggle_star(std::move(on_toggle_star)),
      m_on_zoom_delta(std::move(on_zoom_delta)),
      m_on_wheel_forward(std::move(on_wheel_forward)) {
    SetBackgroundColour(wxColour(wxString::FromUTF8(m_theme.m_chat_bg)));
    setup_layout();
    render_body(false);
}

auto MessageCard::compute_bubble_width(int viewport_width) const noexcept -> int {
    const int usable = std::max(300, viewport_width - (row_margin_h * 2) - 24);
    if (m_role == core::MessageRole::User) {
        return std::clamp(static_cast<int>(static_cast<double>(usable) * 0.72), 260, 760);
    }
    if (m_role == core::MessageRole::System) {
        return std::clamp(static_cast<int>(static_cast<double>(usable) * 0.70), 260, 680);
    }
    // Wider Malama assistant card so code blocks and tables breathe comfortably
    return std::clamp(static_cast<int>(static_cast<double>(usable) * 0.92), 320, 1140);
}

void MessageCard::setup_layout() noexcept {
    const wxColour canvas_bg(wxString::FromUTF8(m_theme.m_chat_bg));
    const auto palette = derive_bubble_palette(m_role, canvas_bg);
    const wxColour fill_col = palette.m_fill;
    const wxColour border_col = palette.m_border;
    wxColour role_fg;
    wxString role_title;

    if (m_role == core::MessageRole::User) {
        role_fg = wxColour(wxString::FromUTF8(m_theme.m_text_accent));
        role_title = wxString::FromUTF8("You");
    } else if (m_role == core::MessageRole::System) {
        role_fg = wxColour(to_wx(constants::secondary_text_color));
        role_title = wxString::FromUTF8("System");
    } else {
        role_fg = wxColour(wxString::FromUTF8(m_theme.m_text_accent));
        role_title = wxString::FromUTF8("Malama");
    }

    auto *row_sizer = new (std::nothrow) wxBoxSizer(wxHORIZONTAL);
    m_bubble_ptr = new (std::nothrow) RoundedBubblePanel(this, canvas_bg, fill_col, border_col);
    if (row_sizer == nullptr || m_bubble_ptr == nullptr) [[unlikely]] {
        delete row_sizer;
        return;
    }

    auto *bubble_sizer = new (std::nothrow) wxBoxSizer(wxVERTICAL);
    auto *header_sizer = new (std::nothrow) wxBoxSizer(wxHORIZONTAL);
    m_role_label_ptr = new (std::nothrow) wxStaticText(m_bubble_ptr, wxID_ANY, role_title);
    m_copy_btn_ptr = new (std::nothrow)
        wxButton(m_bubble_ptr, wxID_ANY, wxString::FromUTF8("📋"), wxDefaultPosition,
                 wxSize(26, 22), wxBU_EXACTFIT | wxBORDER_NONE);
    m_star_btn_ptr = new (std::nothrow)
        wxButton(m_bubble_ptr, wxID_ANY, wxString::FromUTF8(m_is_starred ? "★" : "☆"),
                 wxDefaultPosition, wxSize(30, 26), wxBU_EXACTFIT | wxBORDER_NONE);
    m_html_view_ptr = new (std::nothrow) wxHtmlWindow(
        m_bubble_ptr, wxID_ANY, wxDefaultPosition, wxDefaultSize,
        wxHW_SCROLLBAR_NEVER | wxBORDER_NONE);

    if (bubble_sizer == nullptr || header_sizer == nullptr || m_role_label_ptr == nullptr ||
        m_copy_btn_ptr == nullptr || m_star_btn_ptr == nullptr || m_html_view_ptr == nullptr)
        [[unlikely]] {
        delete bubble_sizer;
        delete header_sizer;
        return;
    }

    m_role_label_ptr->SetForegroundColour(role_fg);
    m_role_label_ptr->SetBackgroundColour(fill_col);
    wxFont header_font = m_role_label_ptr->GetFont();
    header_font.SetPointSize(9);
    header_font.MakeBold();
    m_role_label_ptr->SetFont(header_font);

    auto style_action_btn = [&fill_col](wxButton *btn, const wxColour &fg, const char *tip) {
        btn->SetBackgroundColour(fill_col);
        btn->SetForegroundColour(fg);
        btn->SetCursor(wxCursor(wxCURSOR_HAND));
        btn->SetToolTip(wxString::FromUTF8(tip));
    };

    const wxColour subtle_fg(to_wx(constants::secondary_text_color));
    style_action_btn(m_copy_btn_ptr, subtle_fg, "Copy message");
    style_action_btn(m_star_btn_ptr,
                     m_is_starred ? wxColour("#FCE100") : subtle_fg,
                     "Bookmark / Star message");
    wxFont star_font = m_star_btn_ptr->GetFont();
    star_font.SetPointSize(13);
    star_font.MakeBold();
    m_star_btn_ptr->SetFont(star_font);

    if (m_role == core::MessageRole::System) {
        m_star_btn_ptr->Hide();
        m_copy_btn_ptr->Hide();
    }

    m_html_view_ptr->SetBorders(2);
    m_html_view_ptr->SetStandardFonts(m_theme.m_chat_font_size,
                                      wxString::FromUTF8(m_theme.m_chat_font_family),
                                      wxT("Monospace"));
    m_html_view_ptr->SetBackgroundColour(fill_col);

    header_sizer->Add(m_role_label_ptr, 0, wxALIGN_CENTER_VERTICAL);
    header_sizer->AddStretchSpacer(1);
    header_sizer->Add(m_star_btn_ptr, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 2);
    header_sizer->Add(m_copy_btn_ptr, 0, wxALIGN_CENTER_VERTICAL);

    bubble_sizer->Add(header_sizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, bubble_padding_h);
    bubble_sizer->Add(m_html_view_ptr, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, bubble_padding_v);
    m_bubble_ptr->SetSizer(bubble_sizer);

    // Asymmetric Fluent 2 layout: User on right, Assistant on left, System centered
    if (m_role == core::MessageRole::User) {
        row_sizer->AddStretchSpacer(1);
        row_sizer->Add(m_bubble_ptr, 0, wxTOP | wxBOTTOM | wxRIGHT, row_margin_v);
        row_sizer->AddSpacer(row_margin_h);
    } else if (m_role == core::MessageRole::System) {
        row_sizer->AddStretchSpacer(1);
        row_sizer->Add(m_bubble_ptr, 0, wxTOP | wxBOTTOM, row_margin_v);
        row_sizer->AddStretchSpacer(1);
    } else {
        row_sizer->AddSpacer(row_margin_h);
        row_sizer->Add(m_bubble_ptr, 0, wxTOP | wxBOTTOM | wxLEFT, row_margin_v);
        row_sizer->AddStretchSpacer(1);
    }

    SetSizer(row_sizer);

    m_copy_btn_ptr->Bind(wxEVT_BUTTON, &MessageCard::on_copy_message, this);
    m_star_btn_ptr->Bind(wxEVT_BUTTON, &MessageCard::on_toggle_star_clicked, this);
    m_html_view_ptr->Bind(wxEVT_HTML_LINK_CLICKED, &MessageCard::on_link_clicked, this);
    m_html_view_ptr->Bind(wxEVT_MOUSEWHEEL, &MessageCard::on_html_mouse_wheel, this);
}

void MessageCard::set_markdown(std::string_view markdown, bool is_streaming) noexcept {
    m_raw_markdown.assign(markdown.data(), markdown.size());
    render_body(is_streaming);
}

void MessageCard::apply_theme(const config::AppearanceConfig &theme) noexcept {
    m_theme = theme;
    m_pipeline.set_theme(theme);

    const wxColour canvas_bg(wxString::FromUTF8(m_theme.m_chat_bg));
    SetBackgroundColour(canvas_bg);

    const auto palette = derive_bubble_palette(m_role, canvas_bg);
    const wxColour fill_col = palette.m_fill;
    const wxColour border_col = palette.m_border;

    if (m_bubble_ptr != nullptr) {
        m_bubble_ptr->set_colors(canvas_bg, fill_col, border_col);
    }
    if (m_role_label_ptr != nullptr) {
        m_role_label_ptr->SetBackgroundColour(fill_col);
        if (m_role == core::MessageRole::Assistant) {
            m_role_label_ptr->SetForegroundColour(wxColour(wxString::FromUTF8(m_theme.m_text_accent)));
        }
    }
    if (m_copy_btn_ptr != nullptr) {
        m_copy_btn_ptr->SetBackgroundColour(fill_col);
    }
    if (m_star_btn_ptr != nullptr) {
        m_star_btn_ptr->SetBackgroundColour(fill_col);
    }
    if (m_html_view_ptr != nullptr) {
        m_html_view_ptr->SetStandardFonts(m_theme.m_chat_font_size,
                                          wxString::FromUTF8(m_theme.m_chat_font_family),
                                          wxT("Monospace"));
        m_html_view_ptr->SetBackgroundColour(fill_col);
    }

    render_body(false);
    Refresh(false);
}

void MessageCard::update_viewport_width(int viewport_width) noexcept {
    const int clamped = std::max(360, viewport_width);
    if (std::abs(clamped - m_viewport_width) < 4) {
        return;
    }
    m_viewport_width = clamped;
    sync_html_height();
}

void MessageCard::render_body(bool is_streaming) noexcept {
    if (m_html_view_ptr == nullptr || m_bubble_ptr == nullptr) {
        return;
    }

    m_code_blocks.clear();
    const std::string body_html =
        m_pipeline.process(m_raw_markdown, &m_code_blocks, !is_streaming);

    const wxColour canvas_bg(wxString::FromUTF8(m_theme.m_chat_bg));
    const auto palette = derive_bubble_palette(m_role, canvas_bg);
    const std::string bubble_bg_hex =
        palette.m_fill.GetAsString(wxC2S_HTML_SYNTAX).ToStdString(wxConvUTF8);

    std::string complete_html;
    complete_html.reserve(body_html.size() + 200UZ);
    complete_html += "<html><head><meta charset=\"utf-8\"></head><body bgcolor=\"";
    complete_html += bubble_bg_hex;
    complete_html += "\" text=\"";
    complete_html += m_theme.m_chat_text;
    complete_html += "\" link=\"#7aa2f7\" vlink=\"#7aa2f7\"><font color=\"";
    complete_html += m_theme.m_chat_text;
    complete_html += "\" face=\"";
    complete_html += m_theme.m_chat_font_family;
    complete_html += "\">";
    complete_html += body_html;
    complete_html += "</font></body></html>";

    const int target_bubble_w = compute_bubble_width(m_viewport_width);
    const int inner_w = std::max(180, target_bubble_w - (bubble_padding_v * 2));

    m_html_view_ptr->SetSize(wxSize(inner_w, min_html_height));
    m_html_view_ptr->SetPage(wxString::FromUTF8(complete_html.data(), complete_html.size()));
    sync_html_height();
}

void MessageCard::sync_html_height() noexcept {
    if (m_html_view_ptr == nullptr || m_bubble_ptr == nullptr) {
        return;
    }

    const int target_bubble_w = compute_bubble_width(m_viewport_width);
    const int inner_w = std::max(180, target_bubble_w - (bubble_padding_v * 2));

    int content_h = min_html_height;
    if (auto *root = m_html_view_ptr->GetInternalRepresentation(); root != nullptr) {
        root->Layout(inner_w);
        content_h = std::max(min_html_height, root->GetHeight() + 10);
    }

    m_html_view_ptr->SetMinSize(wxSize(inner_w, content_h));
    m_html_view_ptr->SetSize(wxSize(inner_w, content_h));
    m_bubble_ptr->SetMinSize(wxSize(target_bubble_w, -1));
    m_bubble_ptr->SetMaxSize(wxSize(target_bubble_w, -1));
    m_bubble_ptr->Layout();
    InvalidateBestSize();
    Layout();
}

void MessageCard::on_copy_message(wxCommandEvent &WXUNUSED(event)) noexcept {
    if (m_raw_markdown.empty() || !wxTheClipboard->Open()) {
        return;
    }
    wxTheClipboard->Clear();
    auto *data_obj = new (std::nothrow)
        wxTextDataObject(wxString::FromUTF8(m_raw_markdown.data(), m_raw_markdown.size()));
    if (data_obj != nullptr) {
        wxTheClipboard->SetData(data_obj);
        wxNotificationMessage toast("malama", "Message copied to clipboard.");
        toast.Show(wxICON_INFORMATION);
    }
    wxTheClipboard->Close();
}

void MessageCard::on_toggle_star_clicked(wxCommandEvent &WXUNUSED(event)) noexcept {
    m_is_starred = !m_is_starred;
    if (m_star_btn_ptr != nullptr) {
        m_star_btn_ptr->SetLabel(wxString::FromUTF8(m_is_starred ? "★" : "☆"));
        m_star_btn_ptr->SetForegroundColour(
            m_is_starred ? wxColour("#FCE100") : wxColour(to_wx(constants::secondary_text_color)));
    }
    if (m_on_toggle_star && !m_message_id.empty()) {
        m_on_toggle_star(m_message_id);
    }
}

auto MessageCard::lookup_code_block(std::string_view id_str) const noexcept -> const std::string * {
    std::size_t idx = 0UZ;
    const auto [ptr, ec] = std::from_chars(id_str.data(), id_str.data() + id_str.size(), idx);
    if (ec != std::errc{} || ptr != id_str.data() + id_str.size() || idx >= m_code_blocks.size()) {
        return nullptr;
    }
    return &m_code_blocks[idx];
}

void MessageCard::handle_code_copy(std::string_view id_str) noexcept {
    const std::string *raw_code = lookup_code_block(id_str);
    if (raw_code == nullptr || !wxTheClipboard->Open()) {
        return;
    }
    wxTheClipboard->Clear();
    auto *data_obj = new (std::nothrow)
        wxTextDataObject(wxString::FromUTF8(raw_code->data(), raw_code->size()));
    if (data_obj != nullptr) {
        wxTheClipboard->SetData(data_obj);
        wxNotificationMessage toast("malama", "Code snippet copied to clipboard.");
        toast.Show(wxICON_INFORMATION);
    }
    wxTheClipboard->Close();
}

void MessageCard::handle_code_download(std::string_view id_str) noexcept {
    const std::string *raw_code = lookup_code_block(id_str);
    if (raw_code == nullptr) {
        return;
    }
    wxFileDialog save_dialog(this, "Save code block snippet", "", "", "All files (*.*)|*.*",
                             wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    if (save_dialog.ShowModal() != wxID_OK) {
        return;
    }
    wxFile local_file(save_dialog.GetPath(), wxFile::write);
    if (local_file.IsOpened()) {
        local_file.Write(raw_code->data(), raw_code->size());
        local_file.Close();
        wxNotificationMessage toast("malama", "Source snippet exported successfully.");
        toast.Show(wxICON_INFORMATION);
    }
}

void MessageCard::on_link_clicked(wxHtmlLinkEvent &event) noexcept {
    const wxString link_href = event.GetLinkInfo().GetHref();
    constexpr std::size_t copy_prefix_len = 19UZ;
    constexpr std::size_t down_prefix_len = 23UZ;

    if (link_href.StartsWith("malama://copy_code:")) {
        handle_code_copy(link_href.Mid(copy_prefix_len).ToStdString(wxConvUTF8));
    } else if (link_href.StartsWith("malama://download_code:")) {
        handle_code_download(link_href.Mid(down_prefix_len).ToStdString(wxConvUTF8));
    } else if (link_href.StartsWith("http://") || link_href.StartsWith("https://")) {
        wxLaunchDefaultBrowser(link_href);
    } else {
        event.Skip();
    }
}

void MessageCard::on_html_mouse_wheel(wxMouseEvent &event) noexcept {
    if (event.ControlDown()) {
        if (m_on_zoom_delta) {
            m_on_zoom_delta(event.GetWheelRotation() > 0 ? 1 : -1);
        }
        return;
    }
    if (m_on_wheel_forward) {
        m_on_wheel_forward(event);
    } else {
        event.Skip();
    }
}

}  // namespace malama::ui
