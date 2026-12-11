// Copyright (C) 2026 Reality contributors. GPL-2.0-or-later.
#include "voice_recognition.h"

#include <windows.h>
#include <sapi.h>
#include <sphelper.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <string>
#include <vector>

namespace voice_recognition
{
namespace
{
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

constexpr wchar_t kRule[] = L"RealityVoiceCommands";

struct VoiceCode
{
    uint64_t signature;
    const wchar_t *phrase;
};

constexpr VoiceCode kEnglish[] = {
#include "voice_dictionary.inc"
};

struct State
{
    ComPtr<ISpRecognizer> recognizer;
    ComPtr<ISpRecoContext> context;
    ComPtr<ISpRecoGrammar> grammar;
    ComPtr<ISpStream> stream;
    std::vector<std::wstring> words;
    size_t word_limit = 0;
    bool initialized = false;
    bool uninitialize_com = false;
    bool armed = false;
    bool japanese = false;
    bool allow_test_audio = false;
    bool pressed = false;
    bool listening = false;
    bool have_match = false;
    uint16_t match = 0;
    Clock::time_point released_at{};
};
State g;

std::wstring decode(const uint16_t *words, size_t length, bool japanese)
{
    if (japanese)
    {
        std::array<char, 80> encoded{};
        if (length > encoded.size() / 2)
            return {};
        for (size_t i = 0; i < length; ++i)
        {
            encoded[2 * i] = static_cast<char>(words[i] >> 8);
            encoded[2 * i + 1] = static_cast<char>(words[i]);
        }
        const int bytes = static_cast<int>(length * 2);
        const int count = MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, encoded.data(), bytes, nullptr, 0);
        if (count == 0)
            return {};
        std::wstring text(count, L'\0');
        if (!MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, encoded.data(), bytes, text.data(), count))
            return {};
        return text;
    }

    uint64_t key = 14695981039346656037ull;
    for (size_t i = 0; i < length; ++i)
    {
        key = (key ^ (words[i] >> 8)) * 1099511628211ull;
        key = (key ^ (words[i] & 0xff)) * 1099511628211ull;
    }
    const auto *entry = std::lower_bound(std::begin(kEnglish), std::end(kEnglish), key,
        [](const VoiceCode &code, uint64_t value) { return code.signature < value; });
    return entry != std::end(kEnglish) && entry->signature == key ? entry->phrase : L"";
}

void disable_detection()
{
    if (g.recognizer)
        g.recognizer->SetRecoState(SPRST_INACTIVE_WITH_PURGE);
    g.listening = false;
}

bool initialize(bool japanese)
{
    if (g.initialized)
        return bool(g.recognizer);
    g.initialized = true;
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(result) && result != RPC_E_CHANGED_MODE)
        return false;
    g.uninitialize_com = SUCCEEDED(result);
    ComPtr<ISpObjectToken> engine;
    const auto language = japanese ? L"Language=411" : L"Language=409";
    if (FAILED(SpFindBestToken(SPCAT_RECOGNIZERS, language, nullptr, engine.GetAddressOf())) ||
        FAILED(CoCreateInstance(CLSID_SpInprocRecognizer, nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(g.recognizer.GetAddressOf()))) ||
        FAILED(g.recognizer->SetRecognizer(engine.Get())) ||
        FAILED(g.recognizer->SetRecoState(SPRST_INACTIVE_WITH_PURGE)) ||
        FAILED(g.recognizer->CreateRecoContext(g.context.GetAddressOf())))
    {
        g.recognizer.Reset();
        return false;
    }
    const ULONGLONG events = SPFEI(SPEI_RECOGNITION) | SPFEI(SPEI_FALSE_RECOGNITION) |
                             SPFEI(SPEI_END_SR_STREAM);
    if (FAILED(g.context->SetInterest(events, events)))
    {
        g.recognizer.Reset();
        return false;
    }
    return true;
}

bool rebuild_grammar(bool japanese)
{
    if (!initialize(japanese))
    {
        return false;
    }
    g.grammar.Reset();
    if (FAILED(g.context->CreateGrammar(1, g.grammar.GetAddressOf())) ||
        FAILED(g.grammar->ResetGrammar(japanese ? 0x0411 : 0x0409)))
        return false;
    SPSTATEHANDLE root = nullptr;
    if (FAILED(g.grammar->GetRule(kRule, 1, SPRAF_TopLevel | SPRAF_Dynamic, TRUE, &root)))
        return false;
    bool has_words = false;
    for (size_t i = 0; i < g.words.size(); ++i)
    {
        if (g.words[i].empty())
            continue;
        if (std::find(g.words.begin(), g.words.begin() + i, g.words[i]) != g.words.begin() + i)
            continue;
        SPPROPERTYINFO property{};
        property.pszName = L"word-index";
        property.ulId = 1;
        property.vValue.vt = VT_I4;
        property.vValue.lVal = static_cast<long>(i);
        if (SUCCEEDED(g.grammar->AddWordTransition(root, nullptr, g.words[i].c_str(),
                                                   L" ", SPWT_LEXICAL, 1.0f, &property)))
            has_words = true;

        // Windows may infer a different pronunciation for this proper name.
        if (!japanese && g.words[i] == L"pikachu")
        {
            g.grammar->AddWordTransition(root, nullptr, L"peek a chew",
                                         L" ", SPWT_LEXICAL, 1.0f, &property);
            g.grammar->AddWordTransition(root, nullptr, L"/Pikachu/pikachu/p iy k aa ch uw;",
                                         nullptr, SPWT_LEXICAL, 1.0f, &property);
        }
    }
    return has_words && SUCCEEDED(g.grammar->Commit(0)) &&
           SUCCEEDED(g.grammar->SetRuleState(kRule, nullptr, SPRS_ACTIVE));
}

bool start_detection()
{
    if (!g.grammar)
        return false;
    g.have_match = false;
    g.stream.Reset();
    const wchar_t *fixture = g.allow_test_audio ? _wgetenv(L"REALITY_TEST_VRU_WAV") : nullptr;
    if (fixture && *fixture)
    {
        if (FAILED(CoCreateInstance(CLSID_SpStream, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(g.stream.GetAddressOf()))) ||
            FAILED(g.stream->BindToFile(fixture, SPFM_OPEN_READONLY, nullptr, nullptr, 0)) ||
            FAILED(g.recognizer->SetInput(g.stream.Get(), TRUE)))
            return false;
    }
    else
    {
        ComPtr<ISpAudio> microphone;
        if (FAILED(SpCreateDefaultObjectFromCategoryId(SPCAT_AUDIOIN, microphone.GetAddressOf())) ||
            FAILED(g.recognizer->SetInput(microphone.Get(), TRUE)))
            return false;
    }
    return SUCCEEDED(g.recognizer->SetRecoState(SPRST_ACTIVE));
}

void poll_results()
{
    SPEVENT event{};
    ULONG fetched = 0;
    while (g.context->GetEvents(1, &event, &fetched) == S_OK && fetched == 1)
    {
        if (event.eEventId == SPEI_RECOGNITION)
        {
            auto *result = reinterpret_cast<ISpRecoResult *>(event.lParam);
            SPPHRASE *phrase = nullptr;
            if (result && SUCCEEDED(result->GetPhrase(&phrase)) && phrase)
            {
                for (auto p = phrase->pProperties; p; p = p->pNextSibling)
                {
                    if (p->vValue.vt == VT_I4 && p->vValue.lVal >= 0 &&
                        static_cast<size_t>(p->vValue.lVal) < g.words.size())
                    {
                        g.match = static_cast<uint16_t>(p->vValue.lVal);
                        g.have_match = true;
                        break;
                    }
                }
                CoTaskMemFree(phrase);
            }
        }
        SpClearEvent(&event);
    }
}
}

void allow_test_audio(bool allowed)
{
    g.allow_test_audio = allowed;
}

void close()
{
    disable_detection();
    const bool uninitialize = g.uninitialize_com;
    g.grammar.Reset();
    g.context.Reset();
    g.recognizer.Reset();
    g.stream.Reset();
    g = {};
    if (uninitialize)
        CoUninitialize();
}

void clear_words(uint8_t count)
{
    disable_detection();
    g.armed = false;
    g.have_match = false;
    g.words.clear();
    g.word_limit = count;
    g.grammar.Reset();
}

void add_word(uint16_t length, const uint16_t *word, bool japanese)
{
    if (g.words.size() >= g.word_limit || !word || length > 40)
        return;
    g.japanese = japanese;
    g.words.push_back(decode(word, length, japanese));
}

bool set_mic(bool enabled)
{
    if (enabled && !g.grammar && !g.words.empty() && !rebuild_grammar(g.japanese))
        g.grammar.Reset();
    if (enabled && !g.armed)
        g.pressed = false;
    g.armed = enabled && g.grammar;
    if (!enabled)
        disable_detection();
    return !enabled || g.armed;
}

bool is_speaking(bool pressed)
{
    if (pressed && !g.pressed && g.armed && !g.listening)
        g.listening = start_detection();
    if (!pressed && g.pressed && g.listening)
        g.released_at = Clock::now();
    g.pressed = pressed;

    if (!g.listening)
        return false;
    poll_results();
    if (pressed)
        return true;
    if (g.have_match || Clock::now() - g.released_at >= std::chrono::milliseconds(750))
    {
        disable_detection();
        return false;
    }
    return true;
}

bool read_match(uint16_t &match)
{
    match = g.match;
    const bool found = g.have_match;
    g.have_match = false;
    return found;
}
}
