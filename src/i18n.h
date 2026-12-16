// Spanish / English text. Strings are written inline in both languages at the call site:
//   ImGui::Text("%s", tr("Grabar", "Record"));
// which keeps each translation next to the code that uses it.
#pragma once

enum class Lang { Es, En };

// Current language for the app and the overlays.
Lang CurrentLang();
void SetLang(Lang l);
// Language of the Windows UI (Spanish for any es-* locale, English otherwise).
Lang SystemLang();

inline const char* tr(const char* es, const char* en) { return CurrentLang() == Lang::Es ? es : en; }
inline const wchar_t* trw(const wchar_t* es, const wchar_t* en) { return CurrentLang() == Lang::Es ? es : en; }
