// widget_extra.inc —— 新增小组件：纪念日 / 节日 / 股票 / 汇率 / 习惯养成 / 赛博木鱼 / 记账 / 番茄时钟
// 由 widget.cpp 在 widgets 命名空间内部包含，可直接使用其中的绘制与配置工具。

// ---------------------------------------------------------------- 公共小工具
void ExToday(int& y, int& m, int& d) {
    SYSTEMTIME t; GetLocalTime(&t);
    y = t.wYear; m = t.wMonth; d = t.wDay;
}
int ExTodayEpoch() { int y, m, d; ExToday(y, m, d); return (int)lunar::DaysFromCivil(y, m, d); }
int ExTodayKey() { int y, m, d; ExToday(y, m, d); return y * 10000 + m * 100 + d; }
int ExDateEpoch(int y, int m, int d) { return (int)lunar::DaysFromCivil(y, m, d); }

std::wstring ExFmtInt(long long v) {
    wchar_t b[64]; swprintf(b, 64, L"%lld", v);
    std::wstring s = b, o;
    int cnt = 0;
    for (int i = (int)s.size() - 1; i >= 0; --i) {
        o.push_back(s[i]);
        if (++cnt % 3 == 0 && i > 0) o.push_back(L',');
    }
    std::reverse(o.begin(), o.end());
    return o;
}
std::wstring ExFmtMoney(double v) {
    wchar_t b[64]; swprintf(b, 64, L"%.2f", v);
    std::wstring s = b;
    size_t dot = s.find(L'.');
    std::wstring ip = dot == std::wstring::npos ? s : s.substr(0, dot);
    std::wstring fp = dot == std::wstring::npos ? L"" : s.substr(dot);
    bool neg = !ip.empty() && ip[0] == L'-';
    if (neg) ip = ip.substr(1);
    std::wstring o;
    int cnt = 0;
    for (int i = (int)ip.size() - 1; i >= 0; --i) {
        o.push_back(ip[i]);
        if (++cnt % 3 == 0 && i > 0) o.push_back(L',');
    }
    std::reverse(o.begin(), o.end());
    return (neg ? L"-¥" : L"¥") + o + fp;
}

bool ExReadUtf8(const std::wstring& path, std::string& out) {
    out.clear();
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return false;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n > 0) {
        if (n > 2 * 1024 * 1024) n = 2 * 1024 * 1024;
        out.resize((size_t)n);
        fread(&out[0], 1, (size_t)n, f);
    }
    fclose(f);
    if (out.size() >= 3 && (unsigned char)out[0] == 0xEF && (unsigned char)out[1] == 0xBB && (unsigned char)out[2] == 0xBF)
        out.erase(0, 3);
    return true;
}
void ExWriteUtf8(const std::wstring& path, const std::string& data) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return;
    if (!data.empty()) fwrite(data.data(), 1, data.size(), f);
    fclose(f);
}
std::vector<std::wstring> ExLines(const std::string& txt) {
    std::vector<std::wstring> out;
    size_t p = 0;
    while (p <= txt.size()) {
        size_t e = txt.find('\n', p);
        if (e == std::string::npos) e = txt.size();
        std::string line = txt.substr(p, e - p);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) out.push_back(Utf8ToWide(line));
        if (e == txt.size()) break;
        p = e + 1;
    }
    return out;
}
std::vector<std::wstring> ExSplit(const std::wstring& s, wchar_t sep) {
    std::vector<std::wstring> out; std::wstring cur;
    for (wchar_t c : s) { if (c == sep) { out.push_back(cur); cur.clear(); } else cur.push_back(c); }
    out.push_back(cur);
    return out;
}

// ---------------------------------------------------------------- 纪念日
int ExAnniDays(const AnniItem& it, int& ty, int& tm, int& td) {
    int y, m, d; ExToday(y, m, d);
    if (it.annual) {
        ty = y; tm = it.month; td = min(it.day, lunar::DaysInMonth(ty, tm));
        if (ExDateEpoch(ty, tm, td) < ExTodayEpoch()) {
            ty++;
            td = min(it.day, lunar::DaysInMonth(ty, tm));
        }
    } else {
        ty = it.year; tm = it.month; td = min(it.day, lunar::DaysInMonth(ty, tm));
    }
    return ExDateEpoch(ty, tm, td) - ExTodayEpoch();
}
std::vector<int> ExAnniOrder(const St& s) {
    std::vector<int> ord(s.annis.size());
    for (int i = 0; i < (int)ord.size(); ++i) ord[i] = i;
    std::sort(ord.begin(), ord.end(), [&](int a, int b) {
        int y1, m1, d1, y2, m2, d2;
        int da = ExAnniDays(s.annis[a], y1, m1, d1), db = ExAnniDays(s.annis[b], y2, m2, d2);
        int ka = da >= 0 ? da : 100000 - da, kb = db >= 0 ? db : 100000 - db;
        return ka < kb;
    });
    return ord;
}
void ExSaveAnniv(const St& s) {
    std::string o;
    for (const auto& it : s.annis) {
        char b[64]; snprintf(b, sizeof(b), "%d|%d|%d|%d|", it.year, it.month, it.day, it.annual ? 1 : 0);
        o += b; o += WideToUtf8(it.name); o += "\n";
    }
    ExWriteUtf8(g_cfgDir + L"anniv.txt", o);
}
void ExLoadAnniv(St& s) {
    if (s.anniLoaded) return;
    s.anniLoaded = true;
    std::string txt;
    if (ExReadUtf8(g_cfgDir + L"anniv.txt", txt)) {
        for (auto& ln : ExLines(txt)) {
            auto p = ExSplit(ln, L'|');
            if (p.size() < 5) continue;
            AnniItem it;
            it.year = _wtoi(p[0].c_str()); it.month = max(1, min(12, _wtoi(p[1].c_str())));
            it.day = max(1, min(31, _wtoi(p[2].c_str()))); it.annual = _wtoi(p[3].c_str()) != 0;
            it.name = p[4];
            if (!it.name.empty()) s.annis.push_back(it);
        }
    } else {
        s.annis.push_back({ L"相识纪念日", 2024, 5, 20, true });
        s.annis.push_back({ L"生日", 1998, 8, 18, true });
    }
}
void ExAddAnni(St& s) {
    if (s.anniName.empty() || s.anniDate.empty()) return;
    int y = 0, m = 0, d = 0;
    std::wstring clean = s.anniDate;
    for (wchar_t& ch : clean) if (ch < L'0' || ch > L'9') ch = L' ';
    if (swscanf_s(clean.c_str(), L"%d %d %d", &y, &m, &d) != 3) return;
    if (y < 1900 || y > 2200 || m < 1 || m > 12 || d < 1 || d > lunar::DaysInMonth(y, m)) return;
    s.annis.push_back({ s.anniName, y, m, d, s.anniAnnual });
    s.anniName.clear(); s.anniDate.clear(); s.anniFocus = 0;
    ExSaveAnniv(s);
}
void ExDelAnni(St& s, int idx) {
    if (idx < 0 || idx >= (int)s.annis.size()) return;
    s.annis.erase(s.annis.begin() + idx);
    ExSaveAnniv(s);
}
std::wstring ExAnniDateText(const AnniItem& it) {
    wchar_t b[64];
    if (it.annual) swprintf(b, 64, L"每年 %d 月 %d 日", it.month, it.day);
    else swprintf(b, 64, L"%04d-%02d-%02d", it.year, it.month, it.day);
    return b;
}

// ---------------------------------------------------------------- 节日
struct ExFest { std::wstring name; int y = 0, m = 0, d = 0, days = 0; };
std::vector<ExFest> ExUpcomingFests(int limit) {
    std::vector<ExFest> out;
    const int base = ExTodayEpoch();
    for (int off = 0; off <= 500 && (int)out.size() < limit; ++off) {
        int y, m, d;
        lunar::CivilFromDays((long long)base + off, y, m, d);
        lunar::Date ld = lunar::FromSolar(y, m, d);
        std::wstring f = lunar::Festival(y, m, d, ld);
        if (f.empty()) {
            const wchar_t* st = lunar::SolarTerm(y, m, d);
            if (st && !wcscmp(st, L"清明")) f = L"清明节";
        }
        if (!f.empty()) out.push_back({ f, y, m, d, off });
    }
    return out;
}

// ---------------------------------------------------------------- 股票
void ExSaveStocks(const St& s) {
    std::string o;
    for (const auto& it : s.stocks) {
        char b[160]; snprintf(b, sizeof(b), "%s|%.4f|%.4f|%.4f|%d|", WideToUtf8(it.code).c_str(), it.price, it.prevClose, it.pct, it.ok ? 1 : 0);
        o += b; o += WideToUtf8(it.name); o += "\n";
    }
    ExWriteUtf8(g_cfgDir + L"stocks.txt", o);
}
void ExLoadStocks(St& s) {
    if (s.stockLoaded) return;
    s.stockLoaded = true;
    std::string txt;
    if (ExReadUtf8(g_cfgDir + L"stocks.txt", txt)) {
        for (auto& ln : ExLines(txt)) {
            auto p = ExSplit(ln, L'|');
            if (p.size() < 2) continue;
            StockItem it; it.code = p[0];
            if (p.size() >= 6) {
                it.price = _wtof(p[1].c_str()); it.prevClose = _wtof(p[2].c_str()); it.pct = _wtof(p[3].c_str());
                it.ok = _wtoi(p[4].c_str()) != 0; it.name = p[5];
            } else {
                it.name = p[1];
            }
            if (!it.code.empty()) s.stocks.push_back(it);
        }
    }
    if (s.stocks.empty()) {
        s.stocks = {
            { L"sh000001", L"上证指数", 0, 0, 0, false },
            { L"sz399001", L"深证成指", 0, 0, 0, false },
            { L"sz399006", L"创业板指", 0, 0, 0, false },
            { L"sh600519", L"贵州茅台", 0, 0, 0, false },
        };
    }
}
std::wstring ExNormStockCode(std::wstring in) {
    std::wstring o;
    for (wchar_t c : in) if (c != L' ' && c != L'\t') o.push_back((wchar_t)towlower(c));
    if (o.rfind(L"sh", 0) == 0 || o.rfind(L"sz", 0) == 0 || o.rfind(L"bj", 0) == 0) {
        std::wstring digits = o.substr(2);
        for (wchar_t c : digits) if (c < L'0' || c > L'9') return L"";
        if (digits.size() != 6) return L"";
        return o;
    }
    for (wchar_t c : o) if (c < L'0' || c > L'9') return L"";
    if (o.size() != 6) return L"";
    if (o[0] == L'6' || o[0] == L'5' || o[0] == L'9') return L"sh" + o;
    if (o[0] == L'4' || o[0] == L'8') return L"bj" + o;
    return L"sz" + o;
}

// 后台拉取任务
struct ExQuoteJob {
    HWND hwnd = nullptr;
    int kind = 0;          // 0 = 股票 / 1 = 汇率
    int gen = 0;
    std::vector<StockItem> baseStocks;
    std::vector<StockItem> stocks;
    std::vector<ForexItem> forex;
    bool ok = false;
};
std::wstring ExGbkToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(936, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(936, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
DWORD WINAPI ExQuoteThread(LPVOID param) {
    ExQuoteJob* j = (ExQuoteJob*)param;
    if (j->kind == 0) {
        std::wstring url = L"http://qt.gtimg.cn/q=";
        for (size_t i = 0; i < j->baseStocks.size(); ++i) {
            if (i) url += L",";
            url += j->baseStocks[i].code;
        }
        std::string body;
        if (HttpGet(url.c_str(), body)) {
            std::wstring w = ExGbkToWide(body);
            std::vector<StockItem> res = j->baseStocks;
            for (auto& it : res) {
                const std::wstring key = L"v_" + it.code + L"=";
                size_t p = w.find(key);
                if (p == std::wstring::npos) continue;
                p = w.find(L'"', p);
                if (p == std::wstring::npos) continue;
                size_t e = w.find(L'"', p + 1);
                if (e == std::wstring::npos) continue;
                auto t = ExSplit(w.substr(p + 1, e - p - 1), L'~');
                if (t.size() < 33) continue;
                if (!t[1].empty()) it.name = t[1];
                it.price = _wtof(t[3].c_str());
                it.prevClose = _wtof(t[4].c_str());
                it.pct = _wtof(t[32].c_str());
                it.ok = it.price > 0.0;
            }
            bool any = false;
            for (auto& x : res) if (x.ok) any = true;
            if (any) { j->stocks = res; j->ok = true; }
        }
    } else {
        std::string body;
        if (HttpGet(L"https://open.er-api.com/v6/latest/USD", body)) {
            double baseCny = 0.0;
            if (JsonNum(body, 0, "CNY", baseCny) && baseCny > 0.1) {
                struct Row { const wchar_t* code; const wchar_t* name; };
                static const Row rows[] = {
                    { L"USD", L"美元" }, { L"EUR", L"欧元" }, { L"GBP", L"英镑" }, { L"HKD", L"港币" },
                    { L"JPY", L"日元" }, { L"AUD", L"澳元" }, { L"CAD", L"加元" }, { L"KRW", L"韩元" },
                };
                std::vector<ForexItem> res;
                for (const auto& r : rows) {
                    double v = 1.0;
                    if (wcscmp(r.code, L"USD") != 0) {
                        if (!JsonNum(body, 0, WideToUtf8(r.code).c_str(), v) || v <= 0.0001) continue;
                    }
                    ForexItem it; it.code = r.code; it.name = r.name; it.cny = baseCny / v;
                    res.push_back(it);
                }
                if (res.size() >= 4) { j->forex = res; j->ok = true; }
            }
        }
    }
    if (!PostMessageW(j->hwnd, kMsgQuoteDone, 0, (LPARAM)j)) delete j;
    return 0;
}
void ExStartStockFetch(St& s) {
    if (s.stockBusy || !s.hwnd || s.stocks.empty()) return;
    s.stockBusy = true; s.stockGen++;
    ExQuoteJob* j = new ExQuoteJob();
    j->hwnd = s.hwnd; j->kind = 0; j->gen = s.stockGen; j->baseStocks = s.stocks;
    HANDLE th = CreateThread(nullptr, 0, ExQuoteThread, j, 0, nullptr);
    if (th) CloseHandle(th);
    else { delete j; s.stockBusy = false; }
}
void ExStartForexFetch(St& s) {
    if (s.forexBusy || !s.hwnd) return;
    s.forexBusy = true; s.forexGen++;
    ExQuoteJob* j = new ExQuoteJob();
    j->hwnd = s.hwnd; j->kind = 1; j->gen = s.forexGen;
    HANDLE th = CreateThread(nullptr, 0, ExQuoteThread, j, 0, nullptr);
    if (th) CloseHandle(th);
    else { delete j; s.forexBusy = false; }
}
void ExLoadForex(St& s) {
    if (s.forexLoaded) return;
    s.forexLoaded = true; s.forexOffline = true;
    s.forex = {
        { L"USD", L"美元", 7.2500 }, { L"EUR", L"欧元", 7.8500 }, { L"GBP", L"英镑", 9.1500 },
        { L"HKD", L"港币", 0.9300 }, { L"JPY", L"日元", 0.0470 }, { L"AUD", L"澳元", 4.7500 },
        { L"CAD", L"加元", 5.2500 }, { L"KRW", L"韩元", 0.0053 },
    };
    std::string txt;
    if (ExReadUtf8(g_cfgDir + L"forex.txt", txt)) {
        for (auto& ln : ExLines(txt)) {
            auto p = ExSplit(ln, L'|');
            if (p.size() < 3) continue;
            for (auto& it : s.forex) if (it.code == p[0]) { it.name = p[1]; double v = _wtof(p[2].c_str()); if (v > 0) it.cny = v; }
        }
    }
}
void ExSaveForex(const St& s) {
    std::string o;
    for (const auto& it : s.forex) {
        o += WideToUtf8(it.code) + "|" + WideToUtf8(it.name) + "|";
        char b[64]; snprintf(b, sizeof(b), "%.6f\n", it.cny); o += b;
    }
    ExWriteUtf8(g_cfgDir + L"forex.txt", o);
}
void ExAddStock(St& s) {
    std::wstring code = ExNormStockCode(s.stockInput);
    if (code.empty()) return;
    for (const auto& it : s.stocks) if (it.code == code) { s.stockInput.clear(); return; }
    if (s.stocks.size() >= 12) return;
    s.stocks.push_back({ code, code, 0, 0, 0, false });
    s.stockInput.clear();
    ExSaveStocks(s);
    ExStartStockFetch(s);
}
void ExDelStock(St& s, int idx) {
    if (idx < 0 || idx >= (int)s.stocks.size()) return;
    s.stocks.erase(s.stocks.begin() + idx);
    ExSaveStocks(s);
    ExStartStockFetch(s);
}
// 弹窗线程结果处理（由 WndProc 调用）
void ExHandleQuoteDone(St& s, LPARAM lp) {
    ExQuoteJob* j = (ExQuoteJob*)lp;
    if (!j) return;
    if (j->kind == 0 && s.id == kStock) {
        s.stockBusy = false;
        if (j->gen == s.stockGen) {
            if (j->ok && !j->stocks.empty()) {
                s.stocks = j->stocks; s.stockFailed = false; ExSaveStocks(s);
            } else {
                s.stockFailed = true;
            }
            if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
        }
    } else if (j->kind == 1 && s.id == kForex) {
        s.forexBusy = false;
        if (j->gen == s.forexGen && j->ok && !j->forex.empty()) {
            s.forex = j->forex; s.forexOffline = false; ExSaveForex(s);
            if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
        }
    }
    delete j;
}

// ---------------------------------------------------------------- 习惯养成
void ExSaveHabits(const St& s) {
    std::string o;
    for (const auto& it : s.habits) {
        char b[64]; snprintf(b, sizeof(b), "%d|%d|", it.streak, it.lastDay);
        o += b; o += WideToUtf8(it.name); o += "\n";
    }
    ExWriteUtf8(g_cfgDir + L"habits.txt", o);
}
void ExLoadHabits(St& s) {
    if (s.habitLoaded) return;
    s.habitLoaded = true;
    std::string txt;
    if (ExReadUtf8(g_cfgDir + L"habits.txt", txt)) {
        for (auto& ln : ExLines(txt)) {
            auto p = ExSplit(ln, L'|');
            if (p.size() < 3) continue;
            HabitItem it; it.streak = max(0, _wtoi(p[0].c_str())); it.lastDay = _wtoi(p[1].c_str()); it.name = p[2];
            if (!it.name.empty()) s.habits.push_back(it);
        }
    }
    if (s.habits.empty()) {
        s.habits.push_back({ L"早起", 5, 0 });
        s.habits.push_back({ L"喝水 8 杯", 12, 0 });
        s.habits.push_back({ L"阅读 30 分钟", 3, 0 });
    }
}
void ExToggleHabit(St& s, int idx) {
    if (idx < 0 || idx >= (int)s.habits.size()) return;
    HabitItem& h = s.habits[idx];
    const int today = ExTodayEpoch();
    if (h.lastDay == today) {
        if (h.streak > 0) h.streak--;
        h.lastDay = h.streak > 0 ? today - 1 : 0;
    } else if (h.lastDay == today - 1) {
        h.streak++; h.lastDay = today;
    } else {
        h.streak = 1; h.lastDay = today;
    }
    ExSaveHabits(s);
}
void ExAddHabit(St& s) {
    std::wstring n = s.habitInput;
    while (!n.empty() && n.back() == L' ') n.pop_back();
    if (n.empty() || s.habits.size() >= 12) return;
    s.habits.push_back({ n, 0, 0 });
    s.habitInput.clear();
    ExSaveHabits(s);
}
void ExDelHabit(St& s, int idx) {
    if (idx < 0 || idx >= (int)s.habits.size()) return;
    s.habits.erase(s.habits.begin() + idx);
    ExSaveHabits(s);
}

// ---------------------------------------------------------------- 赛博木鱼
void ExSaveMuyu(const St& s) {
    char b[80]; snprintf(b, sizeof(b), "%lld\n", s.muyuCount);
    ExWriteUtf8(g_cfgDir + L"muyu.txt", b);
}
void ExLoadMuyu(St& s) {
    if (s.muyuLoaded) return;
    s.muyuLoaded = true;
    std::string txt;
    if (ExReadUtf8(g_cfgDir + L"muyu.txt", txt)) s.muyuCount = _wtoi64(Utf8ToWide(txt).c_str());
}
void ExMuyuHit(St& s) {
    s.muyuCount++;
    s.muyuAnim = 1.0f;
    ExSaveMuyu(s);
    if (s.muyuSound) Beep(520, 22);
    if (s.hwnd) SetTimer(s.hwnd, kTimerMuyu, 33, nullptr);
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------- 记账
static const wchar_t* kBookCats[8] = { L"餐饮", L"交通", L"购物", L"居家", L"娱乐", L"医疗", L"工资", L"其他" };
static const Color kBookCatColors[8] = {
    Color(255, 238, 122, 92), Color(255, 86, 158, 214), Color(255, 232, 138, 68), Color(255, 140, 124, 214),
    Color(255, 224, 108, 168), Color(255, 72, 176, 148), Color(255, 70, 178, 112), Color(255, 142, 150, 166),
};
void ExSaveBooks(const St& s) {
    std::string o;
    for (const auto& it : s.books) {
        char b[96]; snprintf(b, sizeof(b), "%d|%.2f|%d|%d\n", it.income ? 1 : 0, it.amount, it.cat, it.dayKey);
        o += b;
    }
    ExWriteUtf8(g_cfgDir + L"book.txt", o);
}
void ExLoadBooks(St& s) {
    if (s.bookLoaded) return;
    s.bookLoaded = true;
    std::string txt;
    if (ExReadUtf8(g_cfgDir + L"book.txt", txt)) {
        for (auto& ln : ExLines(txt)) {
            auto p = ExSplit(ln, L'|');
            if (p.size() < 4) continue;
            BookItem it; it.income = _wtoi(p[0].c_str()) != 0; it.amount = _wtof(p[1].c_str());
            it.cat = max(0, min(7, _wtoi(p[2].c_str()))); it.dayKey = _wtoi(p[3].c_str());
            if (it.amount > 0) s.books.push_back(it);
        }
    }
}
int ExBookCurYm() { return ExTodayKey() / 100; }
int ExBookYm(const St& s) {
    const int cur = ExBookCurYm();
    if (s.bookYM < 200001 || s.bookYM > 209912) return cur;
    return s.bookYM;
}
void ExBookShiftMonth(St& s, int delta) {
    int ym = ExBookYm(s);
    int y = ym / 100, m = ym % 100;
    m += delta;
    while (m < 1) { m += 12; --y; }
    while (m > 12) { m -= 12; ++y; }
    if (y < 2000) { y = 2000; m = 1; }
    if (y > 2099) { y = 2099; m = 12; }
    s.bookYM = y * 100 + m;
}
std::wstring ExBookYmLabel(int ym) {
    wchar_t f[64] = {};
    swprintf(f, 64, Tr(L"%d年%d月", L"%04d-%02d"), ym / 100, ym % 100);
    return f;
}
int ExBookDaysInMonth(int y, int m) {
    static const int dm[12] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
    if (m == 2) {
        const bool leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
        return leap ? 29 : 28;
    }
    return dm[(m >= 1 && m <= 12) ? (m - 1) : 0];
}
int ExBookEntryDayKey(const St& s) {
    const int ym = ExBookYm(s);
    const int today = ExTodayKey();
    if (ym == today / 100) return today;
    const int y = ym / 100, m = ym % 100;
    const int day = min(today % 100, ExBookDaysInMonth(y, m));
    return y * 10000 + m * 100 + day;
}
void ExBookTotalsYm(const St& s, int ym, double& exp, double& inc) {
    exp = 0; inc = 0;
    for (const auto& it : s.books) {
        if (it.dayKey / 100 != ym) continue;
        if (it.income) inc += it.amount; else exp += it.amount;
    }
}
void ExBookMonthTotals(const St& s, double& exp, double& inc) {
    ExBookTotalsYm(s, ExBookCurYm(), exp, inc);
}
int ExBookCountYm(const St& s, int ym) {
    int n = 0;
    for (const auto& it : s.books) if (it.dayKey / 100 == ym) ++n;
    return n;
}
void ExAddBook(St& s) {
    if (s.bookAmount.empty()) return;
    wchar_t* end = nullptr;
    double v = wcstod(s.bookAmount.c_str(), &end);
    if (end == s.bookAmount.c_str() || v <= 0 || v > 99999999.0) return;
    BookItem it; it.income = s.bookIncome; it.amount = v; it.cat = s.bookCat;
    it.dayKey = ExBookEntryDayKey(s);
    s.books.push_back(it);
    s.bookAmount.clear();
    ExSaveBooks(s);
}
void ExDelBook(St& s, int idx) {
    if (idx < 0 || idx >= (int)s.books.size()) return;
    s.books.erase(s.books.begin() + idx);
    ExSaveBooks(s);
}

// ---------------------------------------------------------------- 番茄时钟
int ExPomoSecs(int mode) { return mode == 0 ? 25 * 60 : (mode == 1 ? 5 * 60 : 15 * 60); }
const wchar_t* ExPomoModeName(int mode) { return mode == 0 ? L"专注" : (mode == 1 ? L"短休息" : L"长休息"); }
const wchar_t* ExPomoModeNameEn(int mode) { return mode == 0 ? L"Focus" : (mode == 1 ? L"Short Break" : L"Long Break"); }
void ExSavePomo(const St& s) {
    char b[64]; snprintf(b, sizeof(b), "%d|%d\n", ExTodayKey(), s.pomoDone);
    ExWriteUtf8(g_cfgDir + L"pomo.txt", b);
}
void ExLoadPomo(St& s) {
    if (s.pomoLoaded) return;
    s.pomoLoaded = true;
    s.pomoDone = 0;
    s.pomoDate = ExTodayKey();
    std::string txt;
    if (ExReadUtf8(g_cfgDir + L"pomo.txt", txt)) {
        std::wstring w = Utf8ToWide(txt);
        auto p = ExSplit(w, L'|');
        if (p.size() >= 2 && _wtoi(p[0].c_str()) == ExTodayKey()) s.pomoDone = max(0, _wtoi(p[1].c_str()));
    }
    s.pomoMode = 0; s.pomoRemain = ExPomoSecs(0); s.pomoRunning = false; s.pomoEnd = 0;
}
void ExPomoSetMode(St& s, int mode) {
    if (s.hwnd) KillTimer(s.hwnd, kTimerPomo);
    s.pomoRunning = false;
    s.pomoMode = max(0, min(2, mode));
    s.pomoRemain = ExPomoSecs(s.pomoMode);
}
void ExPomoToggle(St& s) {
    if (s.pomoRunning) {
        DWORD now = GetTickCount();
        int left = s.pomoEnd > now ? (int)((s.pomoEnd - now + 999) / 1000) : 0;
        s.pomoRemain = max(0, left);
        s.pomoRunning = false;
        if (s.hwnd) KillTimer(s.hwnd, kTimerPomo);
    } else {
        if (s.pomoRemain <= 0) s.pomoRemain = ExPomoSecs(s.pomoMode);
        s.pomoEnd = GetTickCount() + (DWORD)s.pomoRemain * 1000u;
        s.pomoRunning = true;
        if (s.hwnd) SetTimer(s.hwnd, kTimerPomo, 250, nullptr);
    }
}
void ExPomoReset(St& s) { ExPomoSetMode(s, s.pomoMode); }
void ExPomoTick(St& s) {
    if (!s.pomoRunning) return;
    DWORD now = GetTickCount();
    int left = s.pomoEnd > now ? (int)((s.pomoEnd - now + 999) / 1000) : 0;
    if (left != s.pomoRemain) {
        s.pomoRemain = left;
        if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
    }
    if (left <= 0) {
        s.pomoRunning = false;
        if (s.hwnd) KillTimer(s.hwnd, kTimerPomo);
        if (s.pomoMode == 0) {
            if (s.pomoDate != ExTodayKey()) { s.pomoDate = ExTodayKey(); s.pomoDone = 0; }
            s.pomoDone++;
            ExSavePomo(s);
        }
        if (s.pomoMode == 0) s.pomoMode = 1;
        else s.pomoMode = 0;
        s.pomoRemain = ExPomoSecs(s.pomoMode);
        MessageBeep(MB_ICONASTERISK);
        if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
    }
}

// ================================================================ 绘制
void ExExtraCard(Graphics& g, int w, int h, const Color& accent) {
    DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 244, 246, 252), accent, kRadius);
}
void ExCloseX(Graphics& g, int w, int h, const Color& c) {
    float x = (float)w - 26.0f, y = 26.0f;
    Pen p(c, 2.0f); p.SetStartCap(LineCapRound); p.SetEndCap(LineCapRound);
    g.DrawLine(&p, x - 6, y - 6, x + 6, y + 6);
    g.DrawLine(&p, x + 6, y - 6, x - 6, y + 6);
}
void ExHeader(Graphics& g, int w, const std::wstring& title, const std::wstring& sub, const Color& accent) {
    SolidBrush dot(accent);
    g.FillEllipse(&dot, 34.0f, 31.0f, 8.0f, 8.0f);
    TextIn(g, title, RectF(50.0f, 22.0f, 500.0f, 36.0f), 24.0f, Color(255, 32, 38, 62), 1, 0, 0);
    TextIn(g, sub, RectF(50.0f, 58.0f, 720.0f, 20.0f), 12.0f, Color(255, 128, 136, 160), 0, 0, 0);
    ExCloseX(g, w, 0, Color(255, 120, 128, 152));
}
void ExField(Graphics& g, float x, float y, float w, float h, const std::wstring& text, const std::wstring& placeholder, bool focused, const Color& accent) {
    FillRound(g, x, y, w, h, 10.0f, Color(255, 247, 248, 252));
    StrokeRound(g, x + 0.5f, y + 0.5f, w - 1.0f, h - 1.0f, 10.0f, focused ? accent : Color(255, 218, 223, 236), focused ? 1.8f : 1.0f);
    if (text.empty()) TextIn(g, placeholder, RectF(x + 12.0f, y, w - 24.0f, h), 13.0f, Color(255, 158, 164, 184), 0, 0, 1);
    else TextIn(g, text, RectF(x + 12.0f, y, w - 24.0f, h), 14.0f, Color(255, 40, 46, 70), 0, 0, 1);
}
void ExButton(Graphics& g, float x, float y, float w, float h, const std::wstring& text, const Color& bg, const Color& fg, bool small = false) {
    FillRound(g, x, y, w, h, 10.0f, bg);
    TextIn(g, text, RectF(x, y, w, h), small ? 12.0f : 13.5f, fg, 1, 1, 1);
}

// ---------------------------------------------------------------- 纪念日绘制
void ExDrawHeart(Graphics& g, float cx, float cy, float r, const Color& c) {
    SolidBrush b(c);
    GraphicsPath p;
    p.AddBezier(cx, cy + r * 0.85f, cx - r * 1.25f, cy + r * 0.05f, cx - r * 0.85f, cy - r * 0.8f, cx, cy - r * 0.28f);
    p.AddBezier(cx, cy - r * 0.28f, cx + r * 0.85f, cy - r * 0.8f, cx + r * 1.25f, cy + r * 0.05f, cx, cy + r * 0.85f);
    p.CloseFigure();
    g.FillPath(&b, &p);
}
void PaintAnni(Graphics& g, St& s, int w, int h) {
    const Color accent(255, 232, 106, 146);
    const Color ink(255, 52, 44, 72), sub(255, 146, 140, 162);
    ExExtraCard(g, w, h, accent);
    auto ord = ExAnniOrder(s);
    int lv = s.sizeLevel;
    if (lv == 0) {
        ExDrawHeart(g, 29.0f, 30.0f, 7.0f, accent);
        TextIn(g, Tr(L"纪念日", L"Anniversary"), RectF(44.0f, 19.0f, 130.0f, 22.0f), 12.5f, ink, 1, 0, 0);
        if (!ord.empty()) {
            const auto& it = s.annis[ord[0]];
            int ty, tm, td; int days = ExAnniDays(it, ty, tm, td);
            TextIn(g, it.name, RectF(14.0f, 42.0f, (float)w - 28.0f, 18.0f), 11.5f, sub, 0, 0, 0);
            wchar_t b[32];
            if (days == 0) wcscpy_s(b, L"就是今天");
            else swprintf(b, 32, days > 0 ? L"还有 %d 天" : L"已过 %d 天", abs(days));
            TextIn(g, b, RectF(14.0f, 60.0f, (float)w - 28.0f, 22.0f), 15.0f, accent, 1, 0, 0);
        } else {
            TextIn(g, Tr(L"点此添加纪念日", L"Click to add"), RectF(14.0f, 48.0f, (float)w - 28.0f, 24.0f), 12.0f, sub, 0, 0, 0);
        }
        return;
    }
    if (lv == 1) {
        ExDrawHeart(g, 25.0f, 26.0f, 6.5f, accent);
        TextIn(g, Tr(L"纪念日", L"Anniversary"), RectF(38.0f, 15.0f, 120.0f, 22.0f), 14.0f, ink, 1, 0, 0);
        if (!ord.empty()) {
            const auto& it = s.annis[ord[0]];
            int ty, tm, td; int days = ExAnniDays(it, ty, tm, td);
            TextIn(g, it.name, RectF(16.0f, 48.0f, (float)w - 32.0f, 26.0f), 15.0f, ink, 1, 1, 0);
            wchar_t b[32];
            if (days == 0) wcscpy_s(b, L"就是今天");
            else swprintf(b, 32, days > 0 ? L"还有 %d 天" : L"已过 %d 天", abs(days));
            TextIn(g, b, RectF(12.0f, 78.0f, (float)w - 24.0f, 40.0f), 26.0f, accent, 1, 1, 0);
            TextIn(g, ExAnniDateText(it), RectF(16.0f, 120.0f, (float)w - 32.0f, 20.0f), 11.5f, sub, 0, 1, 0);
            if (ord.size() > 1) {
                const auto& n = s.annis[ord[1]];
                int y2, m2, d2; int d2n = ExAnniDays(n, y2, m2, d2);
                FillRound(g, 14.0f, 148.0f, (float)w - 28.0f, 24.0f, 7.0f, Color(255, 250, 240, 247));
                TextIn(g, n.name, RectF(22.0f, 148.0f, (float)w - 110.0f, 24.0f), 11.0f, sub, 0, 0, 1);
                wchar_t b2[32]; swprintf(b2, 32, L"%d 天", abs(d2n));
                TextIn(g, b2, RectF((float)w - 76.0f, 148.0f, 56.0f, 24.0f), 11.0f, accent, 1, 2, 1);
            }
        } else {
            TextIn(g, Tr(L"还没有纪念日", L"No anniversaries yet"), RectF(16.0f, 78.0f, (float)w - 32.0f, 30.0f), 12.0f, sub, 0, 1, 0);
            TextIn(g, Tr(L"双击展开添加", L"Double-click to add"), RectF(16.0f, 112.0f, (float)w - 32.0f, 22.0f), 11.0f, sub, 0, 1, 0);
        }
        return;
    }
    if (lv == 2) {
        ExDrawHeart(g, 26.0f, 28.0f, 6.0f, accent);
        TextIn(g, Tr(L"纪念日", L"Anniversary"), RectF(38.0f, 17.0f, 120.0f, 22.0f), 13.5f, ink, 1, 0, 0);
        if (!ord.empty()) {
            const auto& it = s.annis[ord[0]];
            int ty, tm, td; int days = ExAnniDays(it, ty, tm, td);
            TextIn(g, it.name, RectF(18.0f, 50.0f, 168.0f, 24.0f), 14.5f, ink, 1, 0, 0);
            wchar_t b[32];
            if (days == 0) wcscpy_s(b, L"就是今天");
            else swprintf(b, 32, days > 0 ? L"还有 %d 天" : L"已过 %d 天", abs(days));
            TextIn(g, b, RectF(16.0f, 78.0f, 180.0f, 44.0f), 27.0f, accent, 1, 0, 0);
            TextIn(g, ExAnniDateText(it), RectF(18.0f, 128.0f, 170.0f, 20.0f), 11.0f, sub, 0, 0, 0);
            SolidBrush div(Color(255, 236, 232, 240));
            g.FillRectangle(&div, 204.0f, 42.0f, 1.0f, 112.0f);
            int shown = 0;
            for (size_t k = 1; k < ord.size() && shown < 3; ++k, ++shown) {
                const auto& n = s.annis[ord[k]];
                int y2, m2, d2; int dn = ExAnniDays(n, y2, m2, d2);
                float ry = 38.0f + shown * 36.0f;
                SolidBrush dot(accent);
                g.FillEllipse(&dot, 218.0f, ry + 8.0f, 6.0f, 6.0f);
                TextIn(g, n.name, RectF(232.0f, ry, 100.0f, 22.0f), 12.0f, ink, 0, 0, 0);
                wchar_t ds[32]; swprintf(ds, 32, L"%04d-%02d-%02d", y2, m2, d2);
                TextIn(g, ds, RectF(334.0f, ry, 80.0f, 22.0f), 10.0f, sub, 0, 0, 0);
                wchar_t b2[32]; swprintf(b2, 32, L"%d天", abs(dn));
                TextIn(g, b2, RectF((float)w - 62.0f, ry, 46.0f, 22.0f), 11.0f, accent, 1, 2, 0);
            }
            if (shown == 0) TextIn(g, Tr(L"暂无更多纪念日", L"No more"), RectF(222.0f, 76.0f, 170.0f, 24.0f), 11.5f, sub, 0, 0, 0);
        } else {
            TextIn(g, Tr(L"双击展开添加纪念日", L"Double-click to add"), RectF(20.0f, 78.0f, 380.0f, 30.0f), 13.0f, sub, 0, 0, 0);
        }
        return;
    }
    // 展开
    ExHeader(g, w, Tr(L"纪念日", L"Anniversary"), Tr(L"记录重要的日子 · 支持每年重复与单次日期", L"Important dates · yearly or one-time"), accent);
    int y, m, d; ExToday(y, m, d);
    ExField(g, 36, 92, 250, 42, s.anniName, Tr(L"纪念日名称", L"Name"), s.anniFocus == 1, accent);
    ExField(g, 296, 92, 160, 42, s.anniDate, L"2026-05-20", s.anniFocus == 2, accent);
    FillRound(g, 466, 92, 106, 42, 10.0f, s.anniAnnual ? Color(255, 252, 225, 238) : Color(255, 245, 246, 250));
    TextIn(g, s.anniAnnual ? L"✓ 每年重复" : L"每年重复", RectF(466, 92, 106, 42), 12.0f, s.anniAnnual ? accent : sub, 1, 1, 1);
    ExButton(g, 584, 92, 96, 42, Tr(L"添加", L"Add"), accent, Color(255, 255, 255, 255));
    TextIn(g, Tr(L"纪念日列表", L"List"), RectF(36, 146, 300, 20), 12.0f, sub, 1, 0, 0);
    if (ord.empty()) {
        TextIn(g, Tr(L"还没有纪念日，在上方输入名称和日期后点击添加", L"No anniversaries yet. Add one above."), RectF(36, 200, (float)w - 72, 30), 14.0f, sub, 0, 0, 0);
    }
    for (size_t r = 0; r < ord.size() && r < 7; ++r) {
        int idx = ord[r];
        const auto& it = s.annis[idx];
        int ty, tm, td; int days = ExAnniDays(it, ty, tm, td);
        float ry = 176.0f + r * 58.0f;
        FillRound(g, 36, ry, (float)w - 72, 50, 12.0f, Color(255, 250, 246, 250));
        ExDrawHeart(g, 64.0f, ry + 25.0f, 7.0f, accent);
        TextIn(g, it.name, RectF(84.0f, ry + 7.0f, 360.0f, 22.0f), 15.0f, ink, 1, 0, 0);
        TextIn(g, ExAnniDateText(it), RectF(84.0f, ry + 27.0f, 360.0f, 18.0f), 11.0f, sub, 0, 0, 0);
        wchar_t b[40];
        if (days == 0) wcscpy_s(b, L"就是今天");
        else swprintf(b, 40, days > 0 ? L"还有 %d 天" : L"已过 %d 天", abs(days));
        TextIn(g, b, RectF((float)w - 260.0f, ry, 140.0f, 50.0f), 16.0f, accent, 1, 2, 1);
        FillRound(g, (float)w - 104.0f, ry + 9.0f, 56.0f, 32.0f, 8.0f, Color(255, 244, 236, 242));
        TextIn(g, Tr(L"删除", L"Del"), RectF((float)w - 104.0f, ry + 9.0f, 56.0f, 32.0f), 11.5f, Color(255, 170, 80, 104), 1, 1, 1);
    }
    if (ord.size() > 7) TextIn(g, L"…", RectF(36, 588, (float)w - 72, 20), 12.0f, sub, 0, 0, 0);
}

// ---------------------------------------------------------------- 节日绘制
void PaintFestival(Graphics& g, St& s, int w, int h) {
    (void)s;
    const Color accent(255, 228, 96, 72), gold(255, 240, 168, 62);
    const Color ink(255, 52, 38, 48), sub(255, 150, 140, 148);
    auto fs = ExUpcomingFests(8);
    ExExtraCard(g, w, h, accent);
    int lv = s.sizeLevel;
    if (lv == 0) {
        TextIn(g, Tr(L"下一个节日", L"Next Festival"), RectF(16, 16, 160, 20), 11.5f, sub, 0, 0, 0);
        if (!fs.empty()) {
            TextIn(g, fs[0].name, RectF(16, 38, 130, 26), 16.0f, ink, 1, 0, 0);
            TextIn(g, fs[0].days == 0 ? std::wstring(Tr(L"就是今天", L"Today")) : (std::to_wstring(fs[0].days) + std::wstring(Tr(L" 天后", L" days"))), RectF((float)w - 84.0f, 40, 70, 24), 12.5f, accent, 1, 2, 0);
            wchar_t b[32]; swprintf(b, 32, L"%d月%d日", fs[0].m, fs[0].d);
            TextIn(g, b, RectF(16, 66, 140, 18), 10.5f, sub, 0, 0, 0);
        }
        return;
    }
    if (lv == 1) {
        TextIn(g, Tr(L"节日", L"Festivals"), RectF(16, 14, 120, 22), 14.0f, ink, 1, 0, 0);
        if (!fs.empty()) {
            TextIn(g, fs[0].name, RectF(16, 44, 130, 26), 18.0f, accent, 1, 0, 0);
            wchar_t b[32]; swprintf(b, 32, L"%d月%d日", fs[0].m, fs[0].d);
            TextIn(g, b, RectF(16, 72, 120, 18), 11.0f, sub, 0, 0, 0);
            TextIn(g, fs[0].days == 0 ? L"今天" : (std::to_wstring(fs[0].days) + L" 天"), RectF((float)w - 80.0f, 46, 62, 24), 14.0f, accent, 1, 2, 0);
            for (size_t k = 1; k < fs.size() && k <= 2; ++k) {
                float ry = 100.0f + (k - 1) * 32.0f;
                FillRound(g, 12, ry, (float)w - 24, 26, 7.0f, Color(255, 252, 244, 238));
                TextIn(g, fs[k].name, RectF(20, ry, 100, 26), 11.5f, ink, 0, 0, 1);
                TextIn(g, std::to_wstring(fs[k].days) + L"天", RectF((float)w - 62.0f, ry, 46, 26), 11.0f, accent, 1, 2, 1);
            }
        }
        return;
    }
    if (lv == 2) {
        TextIn(g, Tr(L"节日", L"Festivals"), RectF(18, 16, 160, 24), 15.0f, ink, 1, 0, 0);
        if (!fs.empty()) {
            TextIn(g, fs[0].name, RectF(18, 48, 170, 32), 23.0f, accent, 1, 0, 0);
            wchar_t b[40]; swprintf(b, 40, L"%d 月 %d 日 · 还有 %d 天", fs[0].m, fs[0].d, fs[0].days);
            TextIn(g, b, RectF(18, 88, 200, 22), 11.5f, sub, 0, 0, 0);
            if (fs[0].days == 0) TextIn(g, Tr(L"就是今天", L"Today"), RectF(18, 116, 160, 28), 15.0f, accent, 1, 0, 0);
            SolidBrush div(Color(255, 240, 230, 232));
            g.FillRectangle(&div, 214, 40, 1, 116);
            for (size_t k = 1; k < fs.size() && k <= 4; ++k) {
                float ry = 36.0f + (k - 1) * 29.0f;
                TextIn(g, fs[k].name, RectF(230, ry, 100, 22), 12.0f, ink, 0, 0, 0);
                wchar_t db[24]; swprintf(db, 24, L"%d月%d日", fs[k].m, fs[k].d);
                TextIn(g, db, RectF(328, ry, 70, 22), 10.5f, sub, 0, 0, 0);
                TextIn(g, std::to_wstring(fs[k].days) + L"天", RectF((float)w - 66.0f, ry, 50, 22), 11.0f, accent, 1, 2, 0);
            }
        }
        return;
    }
    ExHeader(g, w, Tr(L"节日", L"Festivals"), Tr(L"下一个传统节日与公历节日 · 自动按农历计算", L"Upcoming Chinese lunar & solar festivals"), accent);
    if (fs.empty()) {
        TextIn(g, Tr(L"暂无节日数据", L"No festivals"), RectF(40, 200, (float)w - 80, 30), 14.0f, sub, 0, 0, 0);
        return;
    }
    for (size_t k = 0; k < fs.size() && k < 8; ++k) {
        int col = (int)(k % 2), row = (int)(k / 2);
        float x = 36.0f + col * 490.0f, y = 96.0f + row * 122.0f, cw = 474.0f, ch = 108.0f;
        Color c = Color(255, 232, 96 + (k * 23) % 70, 82), c2 = Color(255, 255, 247, 236);
        FillRoundGrad(g, x, y, cw, ch, 16.0f, c2, Color(255, 250, 238, 230));
        StrokeRound(g, x + 0.5f, y + 0.5f, cw - 1, ch - 1, 16.0f, Color(60, c.GetR(), c.GetG(), c.GetB()));
        FillRound(g, x + 20, y + 22, 64, 64, 18.0f, Color(255, 255, 248, 240));
        wchar_t db[16]; swprintf(db, 16, L"%02d", fs[k].d);
        TextIn(g, db, RectF(x + 20, y + 26, 64, 34), 25.0f, accent, 1, 1, 0);
        wchar_t mb[16]; swprintf(mb, 16, L"%d月", fs[k].m);
        TextIn(g, mb, RectF(x + 20, y + 60, 64, 18), 10.5f, sub, 0, 1, 0);
        TextIn(g, fs[k].name, RectF(x + 102, y + 22, 200, 34), 23.0f, ink, 1, 0, 0);
        wchar_t sb[40]; swprintf(sb, 40, L"%04d-%02d-%02d", fs[k].y, fs[k].m, fs[k].d);
        TextIn(g, sb, RectF(x + 102, y + 62, 200, 20), 12.0f, sub, 0, 0, 0);
        if (fs[k].days == 0) TextIn(g, Tr(L"今天", L"Today"), RectF(x + 310, y + 30, 130, 44), 24.0f, accent, 1, 2, 0);
        else {
            TextIn(g, std::to_wstring(fs[k].days), RectF(x + 310, y + 16, 130, 46), 39.0f, accent, 1, 2, 0);
            TextIn(g, Tr(L"天后", L"days"), RectF(x + 310, y + 64, 130, 20), 12.0f, sub, 0, 2, 0);
        }
    }
}

// ---------------------------------------------------------------- 股票绘制
Color ExUpDownColor(double v) {
    if (v > 0.0001) return Color(255, 226, 68, 68);
    if (v < -0.0001) return Color(255, 32, 168, 120);
    return Color(255, 120, 128, 144);
}
void PaintStock(Graphics& g, St& s, int w, int h) {
    const Color accent(255, 108, 124, 238);
    const Color ink(255, 36, 42, 66), sub(255, 140, 146, 166);
    ExExtraCard(g, w, h, accent);
    int lv = s.sizeLevel;
    auto priceText = [](const StockItem& it) {
        if (!it.ok || it.price <= 0) return std::wstring(L"--");
        wchar_t b[32]; swprintf(b, 32, it.price >= 1000 ? L"%.2f" : L"%.2f", it.price); return std::wstring(b);
    };
    auto pctText = [](const StockItem& it) {
        if (!it.ok) return std::wstring(L"--");
        wchar_t b[32]; swprintf(b, 32, L"%+.2f%%", it.pct); return std::wstring(b);
    };
    if (lv == 0) {
        if (!s.stocks.empty()) {
            const auto& it = s.stocks[0];
            TextIn(g, std::wstring(Tr(L"股票", L"Stocks")) + L" · " + it.name, RectF(16, 15, 170, 20), 11.5f, sub, 0, 0, 0);
            TextIn(g, priceText(it), RectF(16, 38, 120, 28), 18.0f, ink, 1, 0, 0);
            TextIn(g, pctText(it), RectF((float)w - 92.0f, 40, 78, 22), 12.0f, ExUpDownColor(it.pct), 1, 2, 0);
            TextIn(g, it.code, RectF(16, 66, 140, 16), 9.5f, sub, 0, 0, 0);
        }
        return;
    }
    if (lv == 1) {
        TextIn(g, Tr(L"股票", L"Stocks"), RectF(16, 12, 160, 22), 13.5f, ink, 1, 0, 0);
        for (size_t i = 0; i < s.stocks.size() && i < 3; ++i) {
            const auto& it = s.stocks[i];
            float ry = 40.0f + i * 44.0f;
            if (i) { SolidBrush d(Color(255, 236, 238, 246)); g.FillRectangle(&d, 14.0f, ry - 4.0f, (float)w - 28.0f, 1.0f); }
            TextIn(g, it.name, RectF(16, ry, 110, 20), 12.0f, ink, 0, 0, 0);
            TextIn(g, priceText(it), RectF((float)w - 102.0f, ry, 86, 20), 12.0f, ink, 1, 2, 0);
            TextIn(g, pctText(it), RectF((float)w - 102.0f, ry + 20, 86, 16), 10.0f, ExUpDownColor(it.pct), 0, 2, 0);
        }
        return;
    }
    if (lv == 2) {
        TextIn(g, Tr(L"股票", L"Stocks"), RectF(18, 14, 150, 24), 15.0f, ink, 1, 0, 0);
        if (s.stockFailed) TextIn(g, Tr(L"离线", L"Offline"), RectF((float)w - 76.0f, 16, 58, 18), 10.0f, sub, 0, 2, 0);
        for (size_t i = 0; i < s.stocks.size() && i < 4; ++i) {
            const auto& it = s.stocks[i];
            float ry = 44.0f + (float)i * 33.0f;
            SolidBrush dot(ExUpDownColor(it.pct));
            g.FillEllipse(&dot, 19.0f, ry + 10.0f, 6.0f, 6.0f);
            TextIn(g, it.name, RectF(34, ry, 112, 24), 12.0f, ink, 0, 0, 1);
            TextIn(g, priceText(it), RectF(154, ry, 110, 24), 12.5f, ink, 1, 2, 1);
            TextIn(g, pctText(it), RectF(274, ry, 124, 24), 11.5f, ExUpDownColor(it.pct), 1, 2, 1);
            if (i < 3) { SolidBrush d(Color(255, 236, 238, 246)); g.FillRectangle(&d, 20.0f, ry + 29.0f, (float)w - 40.0f, 1.0f); }
        }
        return;
    }
    ExHeader(g, w, Tr(L"股票", L"Stocks"), Tr(L"实时行情来自腾讯财经 · 每 15 秒刷新", L"Quotes from Tencent · refresh every 15s"), accent);
    FillRound(g, (float)w - 166.0f, 20.0f, 104.0f, 34.0f, 10.0f, Color(255, 242, 244, 255));
    TextIn(g, s.stockBusy ? Tr(L"刷新中…", L"Loading…") : Tr(L"刷新行情", L"Refresh"), RectF((float)w - 166.0f, 20.0f, 104.0f, 34.0f), 12.0f, accent, 1, 1, 1);
    if (s.stocks.empty()) {
        TextIn(g, Tr(L"还没有自选股票，在下方输入代码添加", L"Add a stock code below"), RectF(40, 200, (float)w - 80, 30), 14.0f, sub, 0, 0, 0);
    }
    int shown = min((int)s.stocks.size(), 7);
    for (int i = 0; i < shown; ++i) {
        const auto& it = s.stocks[i];
        float ry = 94.0f + i * 60.0f;
        FillRound(g, 36, ry, (float)w - 72, 52, 12.0f, Color(255, 248, 249, 254));
        SolidBrush dot(ExUpDownColor(it.pct));
        g.FillEllipse(&dot, 54.0f, ry + 22.0f, 8.0f, 8.0f);
        TextIn(g, it.name, RectF(74, ry + 6, 320, 22), 15.0f, ink, 1, 0, 0);
        TextIn(g, it.code, RectF(74, ry + 27, 200, 18), 10.5f, sub, 0, 0, 0);
        TextIn(g, priceText(it), RectF((float)w - 400.0f, ry, 150, 52), 17.0f, ink, 1, 2, 1);
        TextIn(g, pctText(it), RectF((float)w - 238.0f, ry, 122, 52), 15.0f, ExUpDownColor(it.pct), 1, 2, 1);
        FillRound(g, (float)w - 100.0f, ry + 10, 52, 32, 8.0f, Color(255, 244, 236, 242));
        TextIn(g, Tr(L"删除", L"Del"), RectF((float)w - 100.0f, ry + 10, 52, 32), 11.0f, Color(255, 170, 80, 104), 1, 1, 1);
    }
    if ((int)s.stocks.size() > 7) TextIn(g, L"…", RectF(40, 514, 100, 20), 12.0f, sub, 0, 0, 0);
    ExField(g, 36, 548, 300, 46, s.stockInput, Tr(L"股票代码，如 sh600519 或 600519", L"Code, e.g. sh600519 or 600519"), true, accent);
    ExButton(g, 348, 548, 96, 46, Tr(L"添加", L"Add"), accent, Color(255, 255, 255, 255));
    TextIn(g, s.stockFailed ? Tr(L"网络拉取失败，显示上次缓存", L"Network failed, showing cache") : Tr(L"回车或点击添加 · 支持沪深北市场", L"Enter to add · SH/SZ/BJ supported"), RectF(462, 548, (float)w - 498.0f, 46), 11.0f, s.stockFailed ? Color(255, 214, 86, 86) : sub, 0, 0, 1);
}

// ---------------------------------------------------------------- 汇率绘制
void PaintForex(Graphics& g, St& s, int w, int h) {
    const Color accent(255, 48, 166, 146);
    const Color ink(255, 34, 48, 62), sub(255, 142, 152, 164);
    ExExtraCard(g, w, h, accent);
    auto rateText = [](double v) {
        wchar_t b[32]; swprintf(b, 32, v >= 10 ? L"%.2f" : (v >= 1 ? L"%.4f" : L"%.5f"), v); return std::wstring(b);
    };
    auto F = [&](const wchar_t* code) -> const ForexItem* {
        for (const auto& it : s.forex) if (it.code == code) return &it;
        return nullptr;
    };
    int lv = s.sizeLevel;
    const ForexItem* usd = F(L"USD");
    if (lv == 0) {
        TextIn(g, Tr(L"汇率", L"Exchange Rate"), RectF(16, 15, 150, 20), 11.5f, sub, 0, 0, 0);
        TextIn(g, L"USD / CNY", RectF(16, 38, 110, 22), 13.0f, ink, 1, 0, 0);
        TextIn(g, usd ? rateText(usd->cny) : L"--", RectF((float)w - 110.0f, 34, 96, 28), 19.0f, accent, 1, 2, 0);
        TextIn(g, s.forexOffline ? Tr(L"离线参考", L"Offline") : Tr(L"实时", L"Live"), RectF(16, 66, 100, 16), 9.5f, s.forexOffline ? sub : accent, 0, 0, 0);
        return;
    }
    if (lv == 1) {
        TextIn(g, Tr(L"汇率", L"Exchange Rate"), RectF(16, 12, 140, 22), 13.5f, ink, 1, 0, 0);
        const wchar_t* codes[4] = { L"USD", L"EUR", L"GBP", L"HKD" };
        for (int i = 0; i < 4; ++i) {
            const ForexItem* it = F(codes[i]);
            if (!it) continue;
            float ry = 40.0f + i * 33.0f;
            if (i) { SolidBrush d(Color(255, 236, 242, 246)); g.FillRectangle(&d, 14.0f, ry - 4.0f, (float)w - 28.0f, 1.0f); }
            TextIn(g, it->code + L" " + it->name, RectF(16, ry, 110, 22), 11.5f, ink, 0, 0, 0);
            TextIn(g, rateText(it->cny), RectF((float)w - 92.0f, ry, 78, 22), 12.0f, accent, 1, 2, 0);
        }
        return;
    }
    if (lv == 2) {
        TextIn(g, Tr(L"汇率", L"Exchange Rate"), RectF(18, 16, 140, 24), 15.0f, ink, 1, 0, 0);
        if (usd) {
            TextIn(g, L"1 USD", RectF(18, 46, 110, 20), 12.0f, sub, 0, 0, 0);
            TextIn(g, L"¥ " + rateText(usd->cny), RectF(18, 68, 180, 48), 30.0f, accent, 1, 0, 0);
            TextIn(g, s.forexOffline ? Tr(L"离线参考汇率", L"Offline reference") : Tr(L"实时汇率 · USD 基准", L"Live · USD base"), RectF(18, 124, 180, 18), 10.5f, sub, 0, 0, 0);
        }
        SolidBrush div(Color(255, 232, 242, 240));
        g.FillRectangle(&div, 204, 42, 1, 112);
        const wchar_t* codes[4] = { L"EUR", L"GBP", L"HKD", L"JPY" };
        for (int i = 0; i < 4; ++i) {
            const ForexItem* it = F(codes[i]);
            if (!it) continue;
            float ry = 38.0f + i * 31.0f;
            TextIn(g, it->code, RectF(220, ry, 46, 22), 11.5f, ink, 1, 0, 0);
            TextIn(g, it->name, RectF(270, ry, 60, 22), 10.5f, sub, 0, 0, 0);
            TextIn(g, rateText(it->cny), RectF((float)w - 108.0f, ry, 92, 22), 12.0f, accent, 1, 2, 0);
        }
        return;
    }
    ExHeader(g, w, Tr(L"汇率", L"Exchange Rate"), Tr(L"数据来自 exchangerate-api · 每 30 分钟自动刷新", L"From exchangerate-api · auto refresh every 30min"), accent);
    FillRound(g, (float)w - 166.0f, 20.0f, 104.0f, 34.0f, 10.0f, Color(255, 234, 248, 244));
    TextIn(g, s.forexBusy ? Tr(L"刷新中…", L"Loading…") : Tr(L"刷新汇率", L"Refresh"), RectF((float)w - 166.0f, 20.0f, 104.0f, 34.0f), 12.0f, accent, 1, 1, 1);
    if (s.forexOffline) {
        FillRound(g, 36, 88, 104, 26, 8.0f, Color(255, 246, 240, 232));
        TextIn(g, Tr(L"离线参考值", L"Offline"), RectF(36, 88, 104, 26), 11.0f, Color(255, 176, 130, 64), 1, 1, 1);
    } else {
        FillRound(g, 36, 88, 78, 26, 8.0f, Color(255, 232, 248, 242));
        TextIn(g, Tr(L"实时", L"Live"), RectF(36, 88, 78, 26), 11.0f, accent, 1, 1, 1);
    }
    for (size_t k = 0; k < s.forex.size() && k < 8; ++k) {
        const auto& it = s.forex[k];
        int col = (int)(k % 2), row = (int)(k / 2);
        float x = 36.0f + col * 490.0f, y = 128.0f + row * 118.0f, cw = 474.0f, ch = 104.0f;
        FillRoundGrad(g, x, y, cw, ch, 16.0f, Color(255, 252, 255, 254), Color(255, 238, 248, 245));
        StrokeRound(g, x + 0.5f, y + 0.5f, cw - 1, ch - 1, 16.0f, Color(60, accent.GetR(), accent.GetG(), accent.GetB()));
        FillRound(g, x + 22, y + 22, 60, 60, 18.0f, Color(255, 255, 255, 255));
        TextIn(g, it.code, RectF(x + 22, y + 28, 60, 26), 15.0f, accent, 1, 1, 0);
        TextIn(g, it.name, RectF(x + 22, y + 54, 60, 18), 10.0f, sub, 0, 1, 0);
        TextIn(g, it.name + L" / CNY", RectF(x + 102, y + 20, 220, 24), 16.0f, ink, 1, 0, 0);
        std::wstring line = L"1 " + it.code + L" = ¥ " + rateText(it.cny);
        TextIn(g, line, RectF(x + 102, y + 50, 330, 30), 19.0f, accent, 1, 0, 0);
        TextIn(g, L"CNY", RectF(x + cw - 76, y + 24, 50, 20), 10.5f, sub, 0, 2, 0);
    }
}

// ---------------------------------------------------------------- 习惯养成绘制
void PaintHabit(Graphics& g, St& s, int w, int h) {
    const Color accent(255, 58, 170, 120);
    const Color ink(255, 36, 50, 66), sub(255, 138, 150, 160);
    ExExtraCard(g, w, h, accent);
    int lv = s.sizeLevel;
    const int today = ExTodayEpoch();
    int doneCnt = 0;
    for (const auto& it : s.habits) if (it.lastDay == today) doneCnt++;
    if (lv == 0) {
        TextIn(g, Tr(L"习惯养成", L"Habits"), RectF(16, 15, 130, 20), 11.5f, sub, 0, 0, 0);
        TextIn(g, std::to_wstring(doneCnt) + L" / " + std::to_wstring(s.habits.size()), RectF(16, 36, 120, 30), 20.0f, accent, 1, 0, 0);
        for (size_t i = 0; i < s.habits.size() && i < 5; ++i) {
            float x = 16.0f + i * 20.0f;
            bool done = s.habits[i].lastDay == today;
            SolidBrush b(done ? accent : Color(255, 228, 234, 238));
            g.FillEllipse(&b, x, 70.0f, 12.0f, 12.0f);
        }
        return;
    }
    if (lv == 1) {
        TextIn(g, Tr(L"习惯养成", L"Habits"), RectF(16, 12, 130, 22), 13.5f, ink, 1, 0, 0);
        TextIn(g, std::to_wstring(doneCnt) + L"/" + std::to_wstring(s.habits.size()), RectF((float)w - 64.0f, 13, 48, 20), 11.5f, accent, 1, 2, 0);
        for (size_t i = 0; i < s.habits.size() && i < 3; ++i) {
            const auto& it = s.habits[i];
            bool done = it.lastDay == today;
            float ry = 48.0f + i * 42.0f;
            FillRound(g, 12, ry, (float)w - 24, 36, 10.0f, done ? Color(255, 232, 248, 240) : Color(255, 247, 249, 252));
            SolidBrush cb(done ? accent : Color(255, 255, 255, 255));
            g.FillEllipse(&cb, 22.0f, ry + 10.0f, 16.0f, 16.0f);
            Pen cp(done ? accent : Color(255, 206, 216, 222), 1.5f);
            g.DrawEllipse(&cp, 22.0f, ry + 10.0f, 16.0f, 16.0f);
            if (done) {
                Pen ck(Color(255, 255, 255, 255), 1.8f); ck.SetStartCap(LineCapRound); ck.SetEndCap(LineCapRound);
                g.DrawLine(&ck, 26.0f, ry + 18.0f, 29.0f, ry + 21.0f);
                g.DrawLine(&ck, 29.0f, ry + 21.0f, 35.0f, ry + 14.0f);
            }
            TextIn(g, it.name, RectF(48, ry, (float)w - 112.0f, 36), 12.0f, done ? Color(255, 30, 120, 86) : ink, done ? 1 : 0, 0, 1);
            TextIn(g, std::to_wstring(it.streak) + L"天", RectF((float)w - 62.0f, ry, 44, 36), 10.5f, accent, 0, 2, 1);
        }
        return;
    }
    if (lv == 2) {
        TextIn(g, Tr(L"习惯养成", L"Habits"), RectF(18, 14, 160, 24), 15.0f, ink, 1, 0, 0);
        TextIn(g, Tr(L"今日 ", L"Today ") + std::to_wstring(doneCnt) + L"/" + std::to_wstring(s.habits.size()), RectF((float)w - 120.0f, 16, 100, 20), 11.0f, accent, 0, 2, 0);
        for (size_t i = 0; i < s.habits.size() && i < 3; ++i) {
            const auto& it = s.habits[i];
            bool done = it.lastDay == today;
            float ry = 46.0f + i * 41.0f;
            FillRound(g, 14, ry, (float)w - 28, 35, 10.0f, done ? Color(255, 232, 248, 240) : Color(255, 248, 250, 253));
            SolidBrush cb(done ? accent : Color(255, 255, 255, 255));
            g.FillEllipse(&cb, 26.0f, ry + 9.5f, 16.0f, 16.0f);
            Pen cp(done ? accent : Color(255, 206, 216, 222), 1.5f);
            g.DrawEllipse(&cp, 26.0f, ry + 9.5f, 16.0f, 16.0f);
            if (done) {
                Pen ck(Color(255, 255, 255, 255), 1.8f); ck.SetStartCap(LineCapRound); ck.SetEndCap(LineCapRound);
                g.DrawLine(&ck, 30.0f, ry + 17.5f, 33.0f, ry + 20.5f);
                g.DrawLine(&ck, 33.0f, ry + 20.5f, 39.0f, ry + 13.5f);
            }
            TextIn(g, it.name, RectF(54, ry, 240, 35), 13.0f, done ? Color(255, 30, 120, 86) : ink, done ? 1 : 0, 0, 1);
            TextIn(g, std::to_wstring(it.streak) + L" 天连续", RectF((float)w - 122.0f, ry, 104, 35), 11.0f, accent, 0, 2, 1);
        }
        return;
    }
    ExHeader(g, w, Tr(L"习惯养成", L"Habits"), Tr(L"每天点一下打卡 · 连续天数自动累计", L"Tap to check in · streaks build automatically"), accent);
    ExField(g, 36, 84, 500, 44, s.habitInput, Tr(L"新的习惯，如：早睡 / 跑步 20 分钟", L"New habit, e.g. Read 20 min"), s.habitFocus, accent);
    ExButton(g, 548, 84, 96, 44, Tr(L"添加", L"Add"), accent, Color(255, 255, 255, 255));
    TextIn(g, Tr(L"今日完成 ", L"Done today ") + std::to_wstring(doneCnt) + L" / " + std::to_wstring(s.habits.size()), RectF((float)w - 240.0f, 84, 180, 44), 12.5f, accent, 0, 2, 1);
    if (s.habits.empty()) TextIn(g, Tr(L"还没有习惯，在上方输入后添加", L"No habits yet. Add one above."), RectF(40, 190, (float)w - 80, 30), 14.0f, sub, 0, 0, 0);
    for (size_t i = 0; i < s.habits.size() && i < 7; ++i) {
        const auto& it = s.habits[i];
        bool done = it.lastDay == today;
        float ry = 150.0f + i * 58.0f;
        FillRound(g, 36, ry, (float)w - 72, 50, 12.0f, done ? Color(255, 234, 248, 241) : Color(255, 247, 249, 252));
        SolidBrush cb(done ? accent : Color(255, 255, 255, 255));
        g.FillEllipse(&cb, 54.0f, ry + 14.0f, 22.0f, 22.0f);
        Pen cp(done ? accent : Color(255, 206, 216, 222), 1.6f);
        g.DrawEllipse(&cp, 54.0f, ry + 14.0f, 22.0f, 22.0f);
        if (done) {
            Pen ck(Color(255, 255, 255, 255), 2.0f); ck.SetStartCap(LineCapRound); ck.SetEndCap(LineCapRound);
            g.DrawLine(&ck, 59.0f, ry + 25.0f, 63.5f, ry + 29.5f);
            g.DrawLine(&ck, 63.5f, ry + 29.5f, 71.0f, ry + 20.5f);
        }
        TextIn(g, it.name, RectF(90, ry, 440, 50), 15.0f, done ? Color(255, 26, 116, 82) : ink, 1, 0, 1);
        TextIn(g, std::to_wstring(it.streak) + Tr(L" 天连续", L" day streak"), RectF((float)w - 292.0f, ry, 170, 50), 13.0f, accent, 0, 2, 1);
        FillRound(g, (float)w - 100.0f, ry + 9, 54, 32, 8.0f, Color(255, 244, 238, 242));
        TextIn(g, Tr(L"删除", L"Del"), RectF((float)w - 100.0f, ry + 9, 54, 32), 11.0f, Color(255, 170, 80, 104), 1, 1, 1);
    }
}

// ---------------------------------------------------------------- 赛博木鱼绘制
void ExMuyuGeom(int lv, int w, int h, float& cx, float& cy, float& r) {
    if (lv == 0) { cx = 50.0f; cy = 44.0f; r = 24.0f; }
    else if (lv == 1) { cx = (float)w * 0.5f; cy = 86.0f; r = 42.0f; }
    else if (lv == 2) { cx = 90.0f; cy = 94.0f; r = 46.0f; }
    else { cx = (float)w * 0.5f; cy = 292.0f; r = 124.0f; }
}
void PaintMuyu(Graphics& g, St& s, int w, int h) {
    const Color gold(255, 244, 200, 112), dim(255, 170, 160, 150);
    GraphicsPath bg; RoundPath(bg, 0, 0, (float)w, (float)h, kRadius);
    LinearGradientBrush lg(PointF(0, 0), PointF((float)w, (float)h), Color(255, 38, 33, 40), Color(255, 19, 18, 24));
    g.FillPath(&lg, &bg);
    StrokeRound(g, 0.5f, 0.5f, (float)w - 1.0f, (float)h - 1.0f, kRadius, Color(70, 240, 196, 110));
    int lv = s.sizeLevel;
    float cx, cy, r;
    ExMuyuGeom(lv, w, h, cx, cy, r);
    float a = max(0.0f, min(1.0f, s.muyuAnim));
    const float scale = 1.0f + 0.06f * a;
    if (lv == 0) {
        TextIn(g, Tr(L"赛博木鱼", L"Cyber Muyu"), RectF(82, 14, 116, 20), 11.5f, gold, 1, 0, 0);
        TextIn(g, L"功德 " + ExFmtInt(s.muyuCount), RectF(82, 36, 118, 24), 14.0f, Color(255, 255, 245, 228), 1, 0, 0);
        TextIn(g, Tr(L"点一下 +1", L"Tap +1"), RectF(82, 61, 110, 16), 9.5f, dim, 0, 0, 0);
    } else if (lv == 1) {
        TextIn(g, Tr(L"赛博木鱼", L"Cyber Muyu"), RectF(0, 12, (float)w, 22), 13.0f, gold, 1, 1, 0);
        TextIn(g, L"功德 " + ExFmtInt(s.muyuCount), RectF(0, 130, (float)w, 28), 18.0f, Color(255, 255, 245, 228), 1, 1, 0);
        TextIn(g, Tr(L"点击木鱼 · 功德 +1", L"Tap the fish · +1 merit"), RectF(0, 158, (float)w, 16), 9.5f, dim, 0, 1, 0);
    } else if (lv == 2) {
        TextIn(g, Tr(L"赛博木鱼", L"Cyber Muyu"), RectF(158, 28, 200, 24), 13.0f, gold, 1, 0, 0);
        TextIn(g, L"功德 " + ExFmtInt(s.muyuCount), RectF(158, 56, 246, 42), 27.0f, Color(255, 255, 245, 228), 1, 0, 0);
        TextIn(g, Tr(L"点击木鱼 · 烦恼清零 · 功德 +1", L"Tap the fish · +1 merit"), RectF(158, 102, 246, 20), 11.0f, dim, 0, 0, 0);
        TextIn(g, Tr(L"功德圆满，心静自然凉", L"Peace of mind, one tap at a time"), RectF(158, 128, 246, 18), 10.0f, Color(255, 136, 128, 120), 0, 0, 0);
    } else {
        TextIn(g, Tr(L"赛博木鱼", L"Cyber Muyu"), RectF(0, 34, (float)w, 40), 26.0f, gold, 1, 1, 0);
        TextIn(g, Tr(L"点击木鱼积功德 · 心诚则灵", L"Tap the wooden fish to gain merit"), RectF(0, 76, (float)w, 22), 12.5f, dim, 0, 1, 0);
        TextIn(g, L"功德 " + ExFmtInt(s.muyuCount), RectF(0, 450, (float)w, 54), 40.0f, Color(255, 255, 246, 230), 1, 1, 0);
        TextIn(g, Tr(L"累计功德 · 每一次敲击都算数", L"Total merit · every tap counts"), RectF(0, 504, (float)w, 20), 12.0f, dim, 0, 1, 0);
    }
    // 敲击光晕
    if (a > 0.01f) {
        float rr = r * (1.15f + (1.0f - a) * 0.55f);
        Pen halo(Color((int)(a * 150.0f), 244, 200, 112), 2.0f + a * 2.0f);
        g.DrawEllipse(&halo, cx - rr, cy - rr, rr * 2.0f, rr * 2.0f);
    }
    DrawGlow(g, cx, cy, r * 2.5f, Color(40, 244, 190, 100));
    // 木鱼本体
    const float rr = r * scale;
    const float yy = cy + a * 2.5f;
    SolidBrush body(Color(255, 162, 102, 56));
    g.FillEllipse(&body, cx - rr, yy - rr * 0.84f, rr * 2.0f, rr * 1.68f);
    SolidBrush bodyHi(Color(255, 204, 138, 78));
    g.FillEllipse(&bodyHi, cx - rr * 0.68f, yy - rr * 0.58f, rr * 1.36f, rr * 0.92f);
    Pen rim(gold, max(2.4f, rr * 0.055f));
    g.DrawEllipse(&rim, cx - rr, yy - rr * 0.84f, rr * 2.0f, rr * 1.68f);
    Pen mouth(Color(255, 92, 48, 24), max(2.0f, rr * 0.06f)); mouth.SetStartCap(LineCapRound); mouth.SetEndCap(LineCapRound);
    g.DrawArc(&mouth, cx - rr * 0.55f, yy - rr * 0.32f, rr * 1.1f, rr * 0.88f, 28.0f, 124.0f);
    SolidBrush hole(Color(255, 68, 36, 24));
    g.FillEllipse(&hole, cx - rr * 0.12f, yy + rr * 0.16f, rr * 0.24f, rr * 0.24f);
    Pen shine(Color(170, 255, 236, 190), max(1.5f, rr * 0.04f)); shine.SetStartCap(LineCapRound);
    g.DrawArc(&shine, cx - rr * 0.68f, yy - rr * 0.62f, rr * 1.16f, rr * 0.86f, 205.0f, 70.0f);
    // 浮动功德 +1
    if (a > 0.02f) {
        int alpha = (int)(a * 255.0f);
        float fy = cy - r * 1.05f - (1.0f - a) * 44.0f;
        Font f(L"Microsoft YaHei UI", lv == 3 ? 26.0f : 14.0f, FontStyleBold, UnitPixel);
        SolidBrush fb(Color(alpha, 255, 226, 150));
        StringFormat sf; sf.SetAlignment(StringAlignmentCenter);
        RectF rc(lv == 3 ? 0.0f : (lv == 2 ? 140.0f : 0.0f), fy, lv == 3 ? (float)w : (lv == 2 ? 270.0f : (float)w), 40.0f);
        g.DrawString(L"功德 +1", 5, &f, rc, &sf, &fb);
    }
}

// ---------------------------------------------------------------- 记账绘制
void PaintBook(Graphics& g, St& s, int w, int h) {
    const Color accent(255, 218, 140, 58), green(255, 54, 168, 118), ink(255, 42, 44, 62), sub(255, 142, 148, 160);
    ExExtraCard(g, w, h, accent);
    double exp = 0, inc = 0;
    ExBookMonthTotals(s, exp, inc);
    int lv = s.sizeLevel;
    if (lv == 0) {
        TextIn(g, Tr(L"记账", L"Expenses"), RectF(16, 15, 130, 20), 11.5f, sub, 0, 0, 0);
        TextIn(g, Tr(L"本月支出", L"Spent this month"), RectF(16, 36, 120, 18), 10.5f, sub, 0, 0, 0);
        TextIn(g, ExFmtMoney(exp), RectF((float)w - 128.0f, 32, 114, 32), 16.5f, accent, 1, 2, 0);
        TextIn(g, Tr(L"收入 ", L"In ") + ExFmtMoney(inc), RectF(16, 64, (float)w - 32, 18), 10.5f, sub, 0, 0, 0);
        return;
    }
    if (lv == 1) {
        TextIn(g, Tr(L"记账", L"Expenses"), RectF(16, 12, 140, 22), 13.5f, ink, 1, 0, 0);
        TextIn(g, Tr(L"本月支出", L"Spent"), RectF(16, 42, 100, 20), 11.0f, sub, 0, 0, 0);
        TextIn(g, ExFmtMoney(exp), RectF(16, 64, (float)w - 32, 38), 24.0f, accent, 1, 0, 0);
        SolidBrush d(Color(255, 238, 238, 244)); g.FillRectangle(&d, 16.0f, 112.0f, (float)w - 32.0f, 1.0f);
        TextIn(g, Tr(L"收入", L"Income"), RectF(16, 122, 60, 20), 11.0f, sub, 0, 0, 0);
        TextIn(g, ExFmtMoney(inc), RectF((float)w - 120.0f, 122, 104, 20), 11.5f, green, 1, 2, 0);
        TextIn(g, Tr(L"结余", L"Balance"), RectF(16, 148, 60, 20), 11.0f, sub, 0, 0, 0);
        TextIn(g, ExFmtMoney(inc - exp), RectF((float)w - 120.0f, 148, 104, 20), 11.5f, inc - exp >= 0 ? green : accent, 1, 2, 0);
        return;
    }
    if (lv == 2) {
        TextIn(g, Tr(L"记账", L"Expenses"), RectF(18, 14, 160, 24), 15.0f, ink, 1, 0, 0);
        TextIn(g, Tr(L"本月支出", L"Spent"), RectF(18, 48, 100, 20), 11.0f, sub, 0, 0, 0);
        TextIn(g, ExFmtMoney(exp), RectF(18, 70, 220, 42), 26.0f, accent, 1, 0, 0);
        TextIn(g, Tr(L"本月收入 ", L"Income ") + ExFmtMoney(inc), RectF(230, 44, (float)w - 248, 22), 11.5f, green, 0, 2, 0);
        TextIn(g, Tr(L"结余 ", L"Balance ") + ExFmtMoney(inc - exp), RectF(230, 70, (float)w - 248, 22), 11.5f, inc - exp >= 0 ? green : accent, 0, 2, 0);
        SolidBrush d(Color(255, 238, 238, 244)); g.FillRectangle(&d, 18.0f, 118.0f, (float)w - 36.0f, 1.0f);
        int shown = 0;
        const int curYm = ExBookCurYm();
        for (int i = (int)s.books.size() - 1; i >= 0 && shown < 2; --i) {
            const auto& it = s.books[i];
            if (it.dayKey / 100 != curYm) continue;
            float ry = 126.0f + shown * 24.0f;
            SolidBrush dot(kBookCatColors[it.cat]);
            g.FillEllipse(&dot, 20.0f, ry + 6.0f, 6.0f, 6.0f);
            TextIn(g, kBookCats[it.cat], RectF(32, ry, 80, 20), 10.5f, ink, 0, 0, 0);
            TextIn(g, std::to_wstring(it.dayKey / 100 % 100) + L"-" + std::to_wstring(it.dayKey % 100), RectF(110, ry, 70, 20), 9.5f, sub, 0, 0, 0);
            TextIn(g, (it.income ? L"+" : L"-") + ExFmtMoney(it.amount), RectF((float)w - 122.0f, ry, 104, 20), 10.5f, it.income ? green : accent, 1, 2, 0);
            ++shown;
        }
        if (shown == 0) TextIn(g, Tr(L"本月还没有记账 · 双击展开记一笔", L"No records this month · double-click to add"), RectF(18, 130, 384, 24), 11.0f, sub, 0, 0, 0);
        return;
    }
    ExHeader(g, w, Tr(L"记账", L"Expenses"), Tr(L"记录每一笔收支 · 支持按月份记录和查询", L"Track income & expenses · browse and record by month"), accent);
    const int viewYm = ExBookYm(s);
    double viewExp = 0, viewInc = 0;
    ExBookTotalsYm(s, viewYm, viewExp, viewInc);
    // 月份切换：‹ 2026年12月 ›（点月份回到当月）
    {
        const float nx = (float)w - 360.0f, ny = 26.0f;
        const bool curMonth = (viewYm == ExBookCurYm());
        FillRound(g, nx, ny, 34, 32, 9.0f, Color(255, 244, 241, 246));
        TextIn(g, L"‹", RectF(nx, ny - 1, 34, 32), 19.0f, ink, 1, 1, 1);
        FillRound(g, nx + 40.0f, ny, 200, 32, 9.0f, curMonth ? Color(255, 247, 244, 242) : Color(255, 255, 241, 224));
        TextIn(g, ExBookYmLabel(viewYm), RectF(nx + 40.0f, ny, 200, 32), 13.0f, curMonth ? ink : Color(255, 160, 92, 28), 1, 1, 1);
        FillRound(g, nx + 246.0f, ny, 34, 32, 9.0f, Color(255, 244, 241, 246));
        TextIn(g, L"›", RectF(nx + 246.0f, ny - 1, 34, 32), 19.0f, ink, 1, 1, 1);
    }
    // 汇总卡（当前查看月份）
    const float sy = 86.0f, sh = 72.0f;
    FillRoundGrad(g, 36, sy, 300, sh, 14.0f, Color(255, 255, 247, 238), Color(255, 252, 238, 224));
    TextIn(g, ExBookYmLabel(viewYm) + Tr(L" 支出", L" Spent"), RectF(54, sy + 10, 240, 20), 11.5f, sub, 0, 0, 0);
    TextIn(g, ExFmtMoney(viewExp), RectF(54, sy + 32, 264, 30), 21.0f, accent, 1, 0, 0);
    FillRoundGrad(g, 348, sy, 300, sh, 14.0f, Color(255, 240, 252, 244), Color(255, 230, 248, 238));
    TextIn(g, ExBookYmLabel(viewYm) + Tr(L" 收入", L" Income"), RectF(366, sy + 10, 240, 20), 11.5f, sub, 0, 0, 0);
    TextIn(g, ExFmtMoney(viewInc), RectF(366, sy + 32, 264, 30), 21.0f, green, 1, 0, 0);
    FillRoundGrad(g, 660, sy, 328, sh, 14.0f, Color(255, 242, 244, 255), Color(255, 232, 236, 252));
    TextIn(g, ExBookYmLabel(viewYm) + Tr(L" 结余", L" Balance"), RectF(678, sy + 10, 260, 20), 11.5f, sub, 0, 0, 0);
    TextIn(g, ExFmtMoney(viewInc - viewExp), RectF(678, sy + 32, 292, 30), 21.0f, viewInc - viewExp >= 0 ? green : accent, 1, 0, 0);
    // 类型 + 金额输入
    FillRound(g, 36, 176, 86, 42, 10.0f, !s.bookIncome ? accent : Color(255, 247, 244, 238));
    TextIn(g, Tr(L"支出", L"Expense"), RectF(36, 176, 86, 42), 13.0f, !s.bookIncome ? Color(255, 255, 255, 255) : sub, 1, 1, 1);
    FillRound(g, 128, 176, 86, 42, 10.0f, s.bookIncome ? green : Color(255, 240, 250, 244));
    TextIn(g, Tr(L"收入", L"Income"), RectF(128, 176, 86, 42), 13.0f, s.bookIncome ? Color(255, 255, 255, 255) : sub, 1, 1, 1);
    ExField(g, 224, 176, 190, 42, s.bookAmount.empty() ? L"" : L"¥ " + s.bookAmount, Tr(L"金额，如 35.5", L"Amount, e.g. 35.5"), s.bookFocus, accent);
    ExButton(g, 424, 176, 96, 42, Tr(L"记一笔", L"Add"), accent, Color(255, 255, 255, 255));
    {
        const int dk = ExBookEntryDayKey(s);
        wchar_t db[32]; swprintf(db, 32, L"%04d-%02d-%02d", dk / 10000, dk / 100 % 100, dk % 100);
        TextIn(g, Tr(L"记入 ", L"Records to ") + std::wstring(db), RectF(534, 176, 420, 42), 11.5f, sub, 0, 0, 1);
    }
    // 分类
    for (int i = 0; i < 8; ++i) {
        float x = 36.0f + i * 96.0f;
        bool on = s.bookCat == i;
        FillRound(g, x, 232, 88, 36, 9.0f, on ? Color(255, 252, 232, 206) : Color(255, 247, 248, 252));
        if (on) StrokeRound(g, x + 0.5f, 232.5f, 87, 35, 9.0f, accent, 1.5f);
        SolidBrush dot(kBookCatColors[i]);
        g.FillEllipse(&dot, x + 10.0f, 246.0f, 8.0f, 8.0f);
        TextIn(g, kBookCats[i], RectF(x + 24, 232, 60, 36), 12.0f, on ? Color(255, 170, 96, 24) : ink, on ? 1 : 0, 0, 1);
    }
    TextIn(g, ExBookYmLabel(viewYm) + Tr(L" 记录", L" Records"), RectF(36, 284, 240, 22), 12.0f, sub, 1, 0, 0);
    TextIn(g, std::to_wstring(ExBookCountYm(s, viewYm)) + Tr(L" 笔", L" items"), RectF((float)w - 140.0f, 284, 104, 22), 11.0f, sub, 0, 2, 0);
    int shown = 0, monthCount = 0;
    for (int idx = (int)s.books.size() - 1; idx >= 0; --idx) {
        const auto& it = s.books[idx];
        if (it.dayKey / 100 != viewYm) continue;
        ++monthCount;
        if (shown >= 6) continue;
        float ry = 316.0f + shown * 47.0f;
        FillRound(g, 36, ry, (float)w - 72, 41, 10.0f, Color(255, 248, 249, 253));
        SolidBrush dot(kBookCatColors[it.cat]);
        g.FillEllipse(&dot, 52.0f, ry + 13.0f, 14.0f, 14.0f);
        TextIn(g, kBookCats[it.cat], RectF(78, ry, 90, 41), 12.5f, ink, 1, 0, 1);
        wchar_t db[32]; swprintf(db, 32, L"%04d-%02d-%02d", it.dayKey / 10000, it.dayKey / 100 % 100, it.dayKey % 100);
        TextIn(g, db, RectF(176, ry, 140, 41), 10.5f, sub, 0, 0, 1);
        TextIn(g, (it.income ? L"+" : L"-") + ExFmtMoney(it.amount), RectF((float)w - 250.0f, ry, 150, 41), 14.0f, it.income ? green : accent, 1, 2, 1);
        FillRound(g, (float)w - 88.0f, ry + 6, 46, 29, 7.0f, Color(255, 244, 236, 242));
        TextIn(g, Tr(L"删除", L"Del"), RectF((float)w - 88.0f, ry + 6, 46, 29), 10.5f, Color(255, 170, 80, 104), 1, 1, 1);
        ++shown;
    }
    if (monthCount == 0) {
        TextIn(g, ExBookYmLabel(viewYm) + Tr(L" 还没有记录，先记一笔吧", L" has no records yet. Add one above."),
               RectF(40, 340, (float)w - 80, 30), 14.0f, sub, 0, 0, 0);
    }
    if (monthCount > 6) TextIn(g, L"…", RectF(40, 604, 80, 18), 11.0f, sub, 0, 0, 0);
}

// ---------------------------------------------------------------- 番茄时钟绘制
Color ExPomoColor(int mode) {
    if (mode == 0) return Color(255, 228, 82, 74);
    if (mode == 1) return Color(255, 54, 168, 118);
    return Color(255, 70, 132, 226);
}
void ExPomoArc(Graphics& g, float cx, float cy, float r, float thick, float prog, const Color& c) {
    Pen bg(Color(255, 236, 236, 242), thick);
    bg.SetStartCap(LineCapRound); bg.SetEndCap(LineCapRound);
    g.DrawArc(&bg, cx - r, cy - r, r * 2.0f, r * 2.0f, -90.0f, 359.5f);
    prog = max(0.0f, min(1.0f, prog));
    if (prog > 0.005f) {
        Pen fg(c, thick);
        fg.SetStartCap(LineCapRound); fg.SetEndCap(LineCapRound);
        g.DrawArc(&fg, cx - r, cy - r, r * 2.0f, r * 2.0f, -90.0f, max(1.0f, prog * 359.5f));
    }
}
std::wstring ExPomoTime(int secs) {
    if (secs < 0) secs = 0;
    wchar_t b[16]; swprintf(b, 16, L"%02d:%02d", secs / 60, secs % 60);
    return b;
}
void PaintPomo(Graphics& g, St& s, int w, int h) {
    const Color c = ExPomoColor(s.pomoMode), ink(255, 40, 40, 56), sub(255, 142, 146, 160);
    ExExtraCard(g, w, h, c);
    int lv = s.sizeLevel;
    const int total = ExPomoSecs(s.pomoMode);
    const float prog = 1.0f - (float)s.pomoRemain / (float)max(1, total);
    if (lv == 0) {
        TextIn(g, Tr(L"番茄时钟", L"Pomodoro"), RectF(16, 15, 120, 20), 11.5f, sub, 0, 0, 0);
        TextIn(g, ExPomoTime(s.pomoRemain), RectF(16, 36, 130, 30), 21.0f, ink, 1, 0, 0);
        TextIn(g, Tr(ExPomoModeName(s.pomoMode), ExPomoModeNameEn(s.pomoMode)), RectF((float)w - 100.0f, 42, 86, 20), 11.0f, c, 1, 2, 0);
        SolidBrush dot(c); g.FillEllipse(&dot, (float)w - 26.0f, 48.0f, 10.0f, 10.0f);
        return;
    }
    if (lv == 1) {
        TextIn(g, Tr(L"番茄时钟", L"Pomodoro"), RectF(16, 12, 120, 22), 13.0f, ink, 1, 0, 0);
        FillRound(g, (float)w - 78.0f, 12, 62, 22, 7.0f, Color(255, 248, 238, 236));
        TextIn(g, Tr(ExPomoModeName(s.pomoMode), ExPomoModeNameEn(s.pomoMode)), RectF((float)w - 78.0f, 12, 62, 22), 10.0f, c, 1, 1, 1);
        ExPomoArc(g, 105.0f, 84.0f, 44.0f, 8.0f, prog, c);
        TextIn(g, ExPomoTime(s.pomoRemain), RectF(65, 62, 80, 30), 21.0f, ink, 1, 1, 1);
        TextIn(g, s.pomoRunning ? Tr(L"进行中", L"Running") : Tr(L"已暂停", L"Paused"), RectF(65, 92, 80, 18), 10.0f, sub, 0, 1, 0);
        ExButton(g, 40, 140, 96, 30, s.pomoRunning ? Tr(L"暂停", L"Pause") : Tr(L"开始", L"Start"), c, Color(255, 255, 255, 255));
        FillRound(g, 146, 140, 34, 30, 9.0f, Color(255, 244, 240, 242));
        TextIn(g, L"↺", RectF(146, 138, 34, 30), 17.0f, sub, 0, 1, 1);
        return;
    }
    if (lv == 2) {
        ExPomoArc(g, 88.0f, 94.0f, 56.0f, 10.0f, prog, c);
        TextIn(g, ExPomoTime(s.pomoRemain), RectF(38, 66, 100, 36), 25.0f, ink, 1, 1, 1);
        TextIn(g, s.pomoRunning ? Tr(L"专注中", L"Running") : Tr(L"已暂停", L"Paused"), RectF(48, 104, 80, 18), 10.0f, sub, 0, 1, 0);
        const wchar_t* mnames[3] = { L"专注", L"短休", L"长休" };
        const wchar_t* mnamesEn[3] = { L"Focus", L"Short", L"Long" };
        for (int i = 0; i < 3; ++i) {
            float x = 168.0f + i * 76.0f;
            bool on = s.pomoMode == i;
            FillRound(g, x, 24, 68, 30, 9.0f, on ? c : Color(255, 247, 246, 250));
            TextIn(g, Tr(mnames[i], mnamesEn[i]), RectF(x, 24, 68, 30), 11.5f, on ? Color(255, 255, 255, 255) : sub, on ? 1 : 0, 1, 1);
        }
        ExButton(g, 168, 78, 132, 42, s.pomoRunning ? Tr(L"暂停计时", L"Pause") : Tr(L"开始专注", L"Start"), c, Color(255, 255, 255, 255));
        FillRound(g, 312, 78, 82, 42, 10.0f, Color(255, 244, 240, 242));
        TextIn(g, Tr(L"重置", L"Reset"), RectF(312, 78, 82, 42), 12.5f, sub, 1, 1, 1);
        TextIn(g, Tr(L"今日完成 ", L"Done today ") + std::to_wstring(s.pomoDone) + Tr(L" 个番茄", L" pomodoros"), RectF(168, 136, 240, 20), 11.5f, c, 0, 0, 0);
        TextIn(g, Tr(L"25 分钟专注 · 5 分钟短休 · 15 分钟长休", L"25 min focus · 5 min break · 15 min long break"), RectF(168, 156, 240, 18), 9.5f, sub, 0, 0, 0);
        return;
    }
    ExHeader(g, w, Tr(L"番茄时钟", L"Pomodoro Timer"), Tr(L"专注 25 分钟 · 短休 5 分钟 · 长休 15 分钟", L"Focus 25 min · Short break 5 min · Long break 15 min"), c);
    const wchar_t* mnames[3] = { L"专注", L"短休", L"长休" };
    const wchar_t* mnamesEn[3] = { L"Focus", L"Short Break", L"Long Break" };
    for (int i = 0; i < 3; ++i) {
        float x = (float)w * 0.5f - 186.0f + i * 128.0f;
        bool on = s.pomoMode == i;
        Color mc = on ? ExPomoColor(i) : Color(255, 247, 246, 250);
        FillRound(g, x, 94, 116, 36, 11.0f, mc);
        TextIn(g, Tr(mnames[i], mnamesEn[i]), RectF(x, 94, 116, 36), 13.0f, on ? Color(255, 255, 255, 255) : sub, on ? 1 : 0, 1, 1);
    }
    ExPomoArc(g, (float)w * 0.5f, 300.0f, 158.0f, 18.0f, prog, c);
    TextIn(g, ExPomoTime(s.pomoRemain), RectF((float)w * 0.5f - 170.0f, 258.0f, 340.0f, 70.0f), 62.0f, ink, 1, 1, 1);
    TextIn(g, Tr(ExPomoModeName(s.pomoMode), ExPomoModeNameEn(s.pomoMode)), RectF((float)w * 0.5f - 120.0f, 330.0f, 240.0f, 26.0f), 15.0f, c, 1, 1, 0);
    TextIn(g, s.pomoRunning ? Tr(L"专注中 · 保持节奏", L"Running · stay focused") : Tr(L"已暂停 · 点击开始继续", L"Paused · press start to continue"), RectF((float)w * 0.5f - 180.0f, 360.0f, 360.0f, 22.0f), 12.0f, sub, 0, 1, 0);
    ExButton(g, (float)w * 0.5f - 178.0f, 512.0f, 170.0f, 50.0f, s.pomoRunning ? Tr(L"暂停", L"Pause") : Tr(L"开始专注", L"Start Focus"), c, Color(255, 255, 255, 255));
    FillRound(g, (float)w * 0.5f + 8.0f, 512.0f, 130.0f, 50.0f, 12.0f, Color(255, 244, 241, 244));
    TextIn(g, Tr(L"重置", L"Reset"), RectF((float)w * 0.5f + 8.0f, 512.0f, 130.0f, 50.0f), 14.0f, ink, 1, 1, 1);
    TextIn(g, Tr(L"今日已完成 ", L"Completed today: ") + std::to_wstring(s.pomoDone) + Tr(L" 个番茄钟", L" pomodoros"), RectF((float)w * 0.5f - 200.0f, 578.0f, 400.0f, 24.0f), 13.0f, c, 0, 1, 0);
}

// ================================================================ 音乐播放
// 本地音频播放（Windows MCI：mp3 / wav / wma / m4a），支持播放列表、播放/暂停、上一首/下一首、
// 进度点击跳转、音量调节；列保存在配置目录 music_playlist.txt，当前曲目/音量保存在 widgets.ini。
// 另接入 BILIBILI 音乐区热门榜单：点击「B站热门」拉取热门歌曲并播放（音频缓存到配置目录 music_cache）。
const wchar_t* kMusicAlias = L"wm_widget_music";
const wchar_t* kMusicPlaylistFile = L"music_playlist.txt";
const wchar_t* kMusicCacheDir = L"music_cache";
bool g_musicMciOpen = false;
void ExMusicLoadArt(St& s, const std::wstring& audioPath);
void ExMusicFetchBili(St& s);
void ExMusicPlayBili(St& s, int idx);
bool ExMusicOpenFile(St& s, const std::wstring& path, bool autoplay);
void ExHandleBiliListDone(St& s, void* lp);
void ExHandleBiliTrackDone(St& s, void* lp);

std::wstring ExMusicStem(const std::wstring& p) {
    size_t sl = p.find_last_of(L"\\/");
    std::wstring n = (sl == std::wstring::npos) ? p : p.substr(sl + 1);
    size_t dot = n.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) n = n.substr(0, dot);
    return n;
}
std::wstring ExMusicTime(int ms) {
    if (ms < 0) ms = 0;
    const int sec = ms / 1000;
    wchar_t b[24];
    swprintf(b, 24, L"%d:%02d", sec / 60, sec % 60);
    return b;
}
const ExBiliSong* ExMusicBiliCur(const St& s) {
    if (s.biliIdx >= 0 && s.biliIdx < (int)s.biliList.size()) return &s.biliList[s.biliIdx];
    return nullptr;
}
std::wstring ExMusicCurTitle(const St& s) {
    if (const ExBiliSong* b = ExMusicBiliCur(s)) return b->title;
    if (s.musicList.empty()) return Tr(L"未添加音乐", L"No music yet");
    const int i = max(0, min(s.musicIdx, (int)s.musicList.size() - 1));
    return ExMusicStem(s.musicList[i]);
}
int ExMusicCurNo(const St& s) {
    if (ExMusicBiliCur(s)) return s.biliIdx;
    return s.musicIdx;
}
int ExMusicCurTotal(const St& s) {
    if (ExMusicBiliCur(s)) return (int)s.biliList.size();
    return (int)s.musicList.size();
}
int ExMusicActiveCount(const St& s) {
    return s.biliShow ? (int)s.biliList.size() : (int)s.musicList.size();
}
const int kMusicListRows = 9;              // 展开面板右侧列表可见行数
const float kMusicListY = 166.0f;
const float kMusicListTrackH = 432.0f;
int ExMusicListMaxScroll(const St& s) {
    return max(0, ExMusicActiveCount(s) - kMusicListRows);
}
int ExMusicScrollTop(const St& s) {
    return max(0, min(s.musicListScroll, ExMusicListMaxScroll(s)));
}
void ExMusicEnsureVisible(St& s, int idx) {
    if (idx < 0) return;
    if (idx < s.musicListScroll) s.musicListScroll = idx;
    else if (idx >= s.musicListScroll + kMusicListRows) s.musicListScroll = idx - kMusicListRows + 1;
    s.musicListScroll = max(0, min(s.musicListScroll, ExMusicListMaxScroll(s)));
}
float ExMusicThumbH(const St& s) {
    const int total = ExMusicActiveCount(s);
    if (total <= kMusicListRows) return kMusicListTrackH;
    return max(28.0f, kMusicListTrackH * (float)kMusicListRows / (float)total);
}
float ExMusicThumbY(const St& s) {
    const int maxSc = ExMusicListMaxScroll(s);
    if (maxSc <= 0) return kMusicListY;
    const float th = ExMusicThumbH(s);
    return kMusicListY + (kMusicListTrackH - th) * (float)ExMusicScrollTop(s) / (float)maxSc;
}
void ExMusicScrollToY(St& s, int py) {
    const int maxSc = ExMusicListMaxScroll(s);
    if (maxSc <= 0) return;
    const float th = ExMusicThumbH(s);
    const float frac = ((float)py - th * 0.5f - kMusicListY) / max(1.0f, kMusicListTrackH - th);
    s.musicListScroll = max(0, min(maxSc, (int)(max(0.0f, min(1.0f, frac)) * maxSc + 0.5f)));
}
void ExMusicCmd(const std::wstring& cmd) {
    if (!g_musicMciOpen) return;
    mciSendStringW(cmd.c_str(), nullptr, 0, nullptr);
}
void ExMusicCloseMci() {
    if (g_musicMciOpen) {
        mciSendStringW((std::wstring(L"stop ") + kMusicAlias).c_str(), nullptr, 0, nullptr);
        mciSendStringW((std::wstring(L"close ") + kMusicAlias).c_str(), nullptr, 0, nullptr);
        g_musicMciOpen = false;
    }
}
void ExMusicApplyVolume(const St& s) {
    if (!g_musicMciOpen) return;
    wchar_t cmd[128];
    swprintf(cmd, 128, L"setaudio %ls volume to %d", kMusicAlias, max(0, min(100, s.musicVol)) * 10);
    mciSendStringW(cmd, nullptr, 0, nullptr);
}
std::wstring ExMusicMciText(const std::wstring& cmd) {
    if (!g_musicMciOpen) return L"";
    wchar_t ret[256] = {};
    if (mciSendStringW(cmd.c_str(), ret, 255, nullptr) != 0) return L"";
    std::wstring r(ret);
    while (!r.empty() && (r.back() == L' ' || r.back() == L'\r' || r.back() == L'\n')) r.pop_back();
    return r;
}
std::wstring ExMusicMode() { return ExMusicMciText(std::wstring(L"status ") + kMusicAlias + L" mode"); }
void ExMusicQuery(const St& s, int& pos, int& len) {
    pos = s.musicPosMs; len = s.musicLenMs;
    if (!g_musicMciOpen) return;
    // 注意：MCI 的命令串与返回缓冲必须分开，复用同一个 buffer 会导致 status 返回空、进度条一直为 0
    std::wstring sl = ExMusicMciText(std::wstring(L"status ") + kMusicAlias + L" length");
    if (!sl.empty()) { int v = _wtoi(sl.c_str()); if (v > 0) len = v; }
    std::wstring sp = ExMusicMciText(std::wstring(L"status ") + kMusicAlias + L" position");
    if (!sp.empty()) { int v = _wtoi(sp.c_str()); if (v >= 0) pos = v; }
}
// ---- 同名 .lrc 歌词：自动读取（UTF-8 / UTF-16 / 本地编码），解析时间轴 ----
std::wstring ExMusicReadTextAuto(const std::wstring& path) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return L"";
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 1024 * 1024) { fclose(f); return L""; }
    std::string b((size_t)n, '\0');
    fread(&b[0], 1, (size_t)n, f);
    fclose(f);
    std::wstring out;
    if (b.size() >= 2 && (unsigned char)b[0] == 0xFF && (unsigned char)b[1] == 0xFE) {
        size_t cnt = (b.size() - 2) / 2;
        out.resize(cnt);
        memcpy(&out[0], b.data() + 2, cnt * 2);
        return out;
    }
    if (b.size() >= 2 && (unsigned char)b[0] == 0xFE && (unsigned char)b[1] == 0xFF) {
        size_t cnt = (b.size() - 2) / 2; out.resize(cnt);
        for (size_t i = 0; i < cnt; ++i) {
            unsigned char hi = (unsigned char)b[2 + i * 2], lo = (unsigned char)b[3 + i * 2];
            out[i] = (wchar_t)((hi << 8) | lo);
        }
        return out;
    }
    const char* p = b.data(); int len = (int)b.size();
    if (len >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) { p += 3; len -= 3; }
    int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, len, nullptr, 0);
    UINT cp = CP_UTF8; DWORD fl = MB_ERR_INVALID_CHARS;
    if (wn <= 0) { cp = CP_ACP; fl = 0; wn = MultiByteToWideChar(cp, fl, p, len, nullptr, 0); }
    if (wn > 0) {
        out.resize((size_t)wn);
        MultiByteToWideChar(cp, fl, p, len, &out[0], wn);
    }
    return out;
}
void ExMusicLoadLyrics(St& s, const std::wstring& audioPath) {
    s.musicLrcTrack = audioPath;
    s.musicLrcMs.clear();
    s.musicLrcText.clear();
    if (audioPath.empty()) return;
    size_t sl = audioPath.find_last_of(L"\\/");
    size_t dot = audioPath.find_last_of(L'.');
    if (dot == std::wstring::npos || (sl != std::wstring::npos && dot < sl)) dot = audioPath.size();
    const std::wstring base = audioPath.substr(0, dot);
    std::wstring lrc = base + L".lrc";
    if (GetFileAttributesW(lrc.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::wstring up = base + L".LRC";
        if (GetFileAttributesW(up.c_str()) == INVALID_FILE_ATTRIBUTES) return;
        lrc = up;
    }
    std::wstring txt = ExMusicReadTextAuto(lrc);
    if (txt.empty()) return;
    struct RawLrc { int ms; std::wstring text; };
    std::vector<RawLrc> raw;
    int offsetMs = 0;
    size_t p = 0;
    while (p <= txt.size()) {
        size_t e = txt.find(L'\n', p);
        if (e == std::wstring::npos) e = txt.size();
        std::wstring line = txt.substr(p, e - p);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        p = (e == txt.size()) ? txt.size() + 1 : e + 1;
        if (line.empty()) continue;
        if (line[0] == L'[') {
            std::wstring low = line.substr(0, min<size_t>(line.size(), 10));
            for (auto& c : low) c = (wchar_t)towlower(c);
            if (low.rfind(L"[offset:", 0) == 0) {
                offsetMs = _wtoi(line.c_str() + 8);
                continue;
            }
        }
        std::vector<int> stamps;
        size_t pos = 0;
        while (pos < line.size() && line[pos] == L'[') {
            size_t close = line.find(L']', pos);
            if (close == std::wstring::npos) break;
            std::wstring tag = line.substr(pos + 1, close - pos - 1);
            size_t colon = tag.find(L':');
            if (colon == std::wstring::npos) break;
            std::wstring a = tag.substr(0, colon), b = tag.substr(colon + 1);
            bool ok = !a.empty() && !b.empty();
            for (wchar_t c : a) if (c < L'0' || c > L'9') { ok = false; break; }
            for (wchar_t c : b) if (!((c >= L'0' && c <= L'9') || c == L'.' || c == L':')) { ok = false; break; }
            if (!ok) break;
            int mm = _wtoi(a.c_str());
            int ss = 0, frac = 0;
            size_t sep = b.find_first_of(L".:");
            if (sep == std::wstring::npos) ss = _wtoi(b.c_str());
            else {
                ss = _wtoi(b.substr(0, sep).c_str());
                std::wstring fr = b.substr(sep + 1);
                while (fr.size() > 3) fr.pop_back();
                frac = _wtoi(fr.c_str());
                if (fr.size() == 2) frac *= 10;
                else if (fr.size() == 1) frac *= 100;
            }
            stamps.push_back(mm * 60000 + ss * 1000 + frac);
            pos = close + 1;
            while (pos < line.size() && line[pos] == L' ') ++pos;
        }
        if (stamps.empty()) continue;
        std::wstring text = line.substr(pos);
        while (!text.empty() && (text.front() == L' ' || text.front() == L'\t')) text.erase(text.begin());
        while (!text.empty() && (text.back() == L' ' || text.back() == L'\t')) text.pop_back();
        for (int st : stamps) {
            RawLrc r; r.ms = max(0, st + offsetMs); r.text = text;
            raw.push_back(r);
        }
    }
    std::sort(raw.begin(), raw.end(), [](const RawLrc& a, const RawLrc& b) { return a.ms < b.ms; });
    for (const auto& r : raw) {
        if (r.text.empty()) continue;
        s.musicLrcMs.push_back(r.ms);
        s.musicLrcText.push_back(r.text);
    }
}
int ExMusicLyricIndex(const St& s) {
    int cur = -1;
    const int pos = s.musicPosMs + 80;
    for (size_t i = 0; i < s.musicLrcMs.size(); ++i) {
        if (s.musicLrcMs[i] <= pos) cur = (int)i;
        else break;
    }
    return cur;
}
// ---- BILIBILI 热门音乐：榜单接口 / 音频流解析 / 后台下载 ----
const wchar_t* kBiliJsonHdr = L"Referer: https://www.bilibili.com/\r\nAccept: application/json, text/plain, */*\r\n";
const wchar_t* kBiliMediaHdr = L"Referer: https://www.bilibili.com/\r\nAccept: */*\r\n";
bool ExBiliHttpGet(const std::wstring& url, const wchar_t* hdr, std::string& out, DWORD maxBytes = 3 * 1024 * 1024) {
    out.clear();
    HINTERNET hi = InternetOpenW(L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0 Safari/537.36",
                                 INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!hi) return false;
    DWORD to = 12000;
    InternetSetOptionW(hi, INTERNET_OPTION_CONNECT_TIMEOUT, &to, sizeof(to));
    InternetSetOptionW(hi, INTERNET_OPTION_SEND_TIMEOUT, &to, sizeof(to));
    InternetSetOptionW(hi, INTERNET_OPTION_RECEIVE_TIMEOUT, &to, sizeof(to));
    HINTERNET hu = InternetOpenUrlW(hi, url.c_str(), hdr, -1,
                                    INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_NO_UI, 0);
    if (!hu) { InternetCloseHandle(hi); return false; }
    char buf[8192];
    DWORD n = 0;
    while (InternetReadFile(hu, buf, sizeof(buf), &n) && n > 0) {
        out.append(buf, n);
        if (out.size() > maxBytes) break;
    }
    InternetCloseHandle(hu);
    InternetCloseHandle(hi);
    return !out.empty();
}
bool ExBiliDownloadFile(const std::wstring& url, const wchar_t* hdr, const std::wstring& dst) {
    HINTERNET hi = InternetOpenW(L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0 Safari/537.36",
                                 INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!hi) return false;
    DWORD to = 15000;
    InternetSetOptionW(hi, INTERNET_OPTION_CONNECT_TIMEOUT, &to, sizeof(to));
    InternetSetOptionW(hi, INTERNET_OPTION_SEND_TIMEOUT, &to, sizeof(to));
    InternetSetOptionW(hi, INTERNET_OPTION_RECEIVE_TIMEOUT, &to, sizeof(to));
    HINTERNET hu = InternetOpenUrlW(hi, url.c_str(), hdr, -1,
                                    INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_NO_UI, 0);
    if (!hu) { InternetCloseHandle(hi); return false; }
    const std::wstring tmp = dst + L".part";
    FILE* f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0 || !f) {
        InternetCloseHandle(hu); InternetCloseHandle(hi); return false;
    }
    char buf[65536];
    DWORD n = 0;
    long long total = 0;
    bool ok = true;
    while (InternetReadFile(hu, buf, sizeof(buf), &n) && n > 0) {
        if (fwrite(buf, 1, n, f) != n) { ok = false; break; }
        total += n;
        if (total > 120LL * 1024 * 1024) { ok = false; break; }
    }
    fclose(f);
    InternetCloseHandle(hu);
    InternetCloseHandle(hi);
    if (!ok || total < 2048) { DeleteFileW(tmp.c_str()); return false; }
    if (!MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}
bool ExJsonRawStr(const std::string& s, size_t from, const char* key, std::string& raw) {
    raw.clear();
    size_t p = 0;
    if (!JsonKeyPos(s, from, key, p)) return false;
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) ++p;
    if (p >= s.size() || s[p] != '"') return false;
    ++p;
    size_t st = p;
    bool esc = false;
    for (; p < s.size(); ++p) {
        const char c = s[p];
        if (esc) { esc = false; continue; }
        if (c == '\\') { esc = true; continue; }
        if (c == '"') { raw = s.substr(st, p - st); return true; }
    }
    return false;
}
std::wstring ExDecodeJsonStr(const std::string& raw, bool stripTags = true) {
    std::wstring w = DecodeJsonString(raw);
    if (stripTags) {
        std::wstring o;
        bool inTag = false;
        for (wchar_t c : w) {
            if (c == L'<') { inTag = true; continue; }
            if (c == L'>') { inTag = false; continue; }
            if (!inTag) o.push_back(c);
        }
        w.swap(o);
    }
    auto repl = [&](const wchar_t* a, const wchar_t* b) {
        const size_t al = wcslen(a);
        for (size_t p = w.find(a); p != std::wstring::npos; p = w.find(a, p + wcslen(b))) w.replace(p, al, b);
    };
    repl(L"&amp;", L"&"); repl(L"&quot;", L"\""); repl(L"&#39;", L"'"); repl(L"&lt;", L"<"); repl(L"&gt;", L">");
    return w;
}
std::vector<std::string> ExJsonObjectsInArray(const std::string& s, const char* arrayKey) {
    std::vector<std::string> out;
    const std::string k = std::string("\"") + arrayKey + "\":";
    size_t pos = s.find(k);
    if (pos == std::string::npos) return out;
    size_t p = s.find('[', pos + k.size());
    if (p == std::string::npos) return out;
    ++p;
    while (p < s.size() && out.size() < 120) {
        while (p < s.size() && s[p] != '{' && s[p] != ']') ++p;
        if (p >= s.size() || s[p] == ']') break;
        const size_t st = p;
        int depth = 0;
        bool inStr = false, esc = false;
        for (; p < s.size(); ++p) {
            const char c = s[p];
            if (inStr) {
                if (esc) esc = false;
                else if (c == '\\') esc = true;
                else if (c == '"') inStr = false;
                continue;
            }
            if (c == '"') inStr = true;
            else if (c == '{') ++depth;
            else if (c == '}') { --depth; if (depth == 0) { ++p; break; } }
        }
        if (depth != 0) break;
        out.push_back(s.substr(st, p - st));
    }
    return out;
}
std::vector<ExBiliSong> ExBiliParseRank(const std::string& body) {
    std::vector<ExBiliSong> out;
    for (const std::string& item : ExJsonObjectsInArray(body, "list")) {
        if (out.size() >= 30) break;
        ExBiliSong song;
        std::string raw;
        if (!ExJsonRawStr(item, 0, "bvid", raw)) continue;
        song.bvid = ExDecodeJsonStr(raw, false);
        double cid = 0, dur = 0;
        if (!JsonNum(item, 0, "cid", cid) || cid <= 0) continue;
        song.cid = (long long)(cid + 0.5);
        if (ExJsonRawStr(item, 0, "title", raw)) song.title = ExDecodeJsonStr(raw);
        if (song.title.empty()) song.title = song.bvid;
        size_t op = 0;
        if (JsonKeyPos(item, 0, "owner", op) && ExJsonRawStr(item, op, "name", raw)) {
            song.owner = ExDecodeJsonStr(raw);
        }
        if (JsonNum(item, 0, "duration", dur)) song.duration = (int)(dur + 0.5);
        if (song.bvid.empty()) continue;
        out.push_back(std::move(song));
    }
    return out;
}
std::vector<std::wstring> ExBiliParseAudioUrls(const std::string& body) {
    struct Cand { double bw = 0; std::wstring base; std::vector<std::wstring> backups; };
    Cand best;
    for (const std::string& item : ExJsonObjectsInArray(body, "audio")) {
        double bw = 0;
        JsonNum(item, 0, "bandwidth", bw);
        std::string raw;
        std::wstring base;
        if (ExJsonRawStr(item, 0, "baseUrl", raw) || ExJsonRawStr(item, 0, "base_url", raw)) {
            base = ExDecodeJsonStr(raw, false);
        }
        if (base.empty()) continue;
        Cand c;
        c.bw = bw;
        c.base = base;
        // 备用 CDN 地址
        const std::string bk = "\"backupUrl\":[";
        size_t bp = item.find(bk);
        if (bp == std::string::npos) { bp = item.find("\"backup_url\":["); }
        if (bp != std::string::npos) {
            size_t q = bp + 12;
            for (int k = 0; k < 3 && q < item.size(); ++k) {
                const size_t a = item.find('"', q);
                if (a == std::string::npos) break;
                bool esc = false; size_t e = a + 1;
                for (; e < item.size(); ++e) {
                    if (esc) { esc = false; continue; }
                    if (item[e] == '\\') { esc = true; continue; }
                    if (item[e] == '"') break;
                }
                if (e >= item.size()) break;
                c.backups.push_back(ExDecodeJsonStr(item.substr(a + 1, e - a - 1), false));
                q = e + 1;
            }
        }
        if (c.bw > best.bw) best = std::move(c);
    }
    std::vector<std::wstring> urls;
    if (!best.base.empty()) urls.push_back(best.base);
    for (auto& u : best.backups) if (!u.empty()) urls.push_back(u);
    return urls;
}
std::wstring ExMusicBiliCachePath(const std::wstring& bvid) {
    return g_cfgDir + kMusicCacheDir + L"\\" + bvid + L".m4a";
}
struct ExBiliListPayload {
    bool ok = false;
    int gen = 0;
    std::vector<ExBiliSong> songs;
    std::wstring err;
};
struct ExBiliTrackPayload {
    bool ok = false;
    int idx = -1, gen = 0;
    std::wstring path, err;
};
struct ExBiliListArg { HWND hwnd = nullptr; int gen = 0; };
struct ExBiliTrackArg { HWND hwnd = nullptr; int idx = -1, gen = 0; std::wstring bvid; long long cid = 0; };
DWORD WINAPI ExBiliListThread(LPVOID lp) {
    ExBiliListArg* a = (ExBiliListArg*)lp;
    ExBiliListPayload* r = new ExBiliListPayload();
    r->gen = a->gen;
    std::string body;
    if (ExBiliHttpGet(L"https://api.bilibili.com/x/web-interface/ranking/v2?rid=3&type=all", kBiliJsonHdr, body)) {
        r->songs = ExBiliParseRank(body);
    }
    if (!r->songs.empty()) r->ok = true;
    else r->err = Tr(L"B站热门音乐加载失败，请检查网络后重试", L"Failed to load Bilibili hot music. Check your network and retry.");
    HWND hw = a->hwnd;
    if (IsWindow(hw) && PostMessageW(hw, kMsgBiliListDone, 0, (LPARAM)r)) {}
    else delete r;
    delete a;
    return 0;
}
DWORD WINAPI ExBiliTrackThread(LPVOID lp) {
    ExBiliTrackArg* a = (ExBiliTrackArg*)lp;
    ExBiliTrackPayload* r = new ExBiliTrackPayload();
    r->idx = a->idx;
    r->gen = a->gen;
    CreateDirectoryW((g_cfgDir + kMusicCacheDir).c_str(), nullptr);
    const std::wstring cache = ExMusicBiliCachePath(a->bvid);
    const bool cached = (GetFileAttributesW(cache.c_str()) != INVALID_FILE_ATTRIBUTES &&
                         GetFileAttributesW(cache.c_str()) != FILE_ATTRIBUTE_DIRECTORY);
    if (cached) {
        WIN32_FILE_ATTRIBUTE_DATA fad = {};
        if (GetFileAttributesExW(cache.c_str(), GetFileExInfoStandard, &fad) &&
            (fad.nFileSizeHigh > 0 || fad.nFileSizeLow > 4096)) {
            r->ok = true;
            r->path = cache;
        }
    }
    if (!r->ok) {
        wchar_t ub[512];
        swprintf(ub, 512, L"https://api.bilibili.com/x/player/playurl?bvid=%ls&cid=%lld&qn=0&fnval=16&fourk=0",
                 a->bvid.c_str(), a->cid);
        std::string body;
        if (ExBiliHttpGet(ub, kBiliJsonHdr, body, 512 * 1024)) {
            std::vector<std::wstring> urls = ExBiliParseAudioUrls(body);
            for (const auto& u : urls) {
                if (ExBiliDownloadFile(u, kBiliMediaHdr, cache)) {
                    r->ok = true;
                    r->path = cache;
                    break;
                }
            }
        }
        if (!r->ok) r->err = Tr(L"B站音频获取失败，请稍后重试", L"Failed to load audio from Bilibili. Please try again later.");
    }
    HWND hw = a->hwnd;
    if (IsWindow(hw) && PostMessageW(hw, kMsgBiliTrackDone, 0, (LPARAM)r)) {}
    else delete r;
    delete a;
    return 0;
}
void ExMusicFetchBili(St& s) {
    if (s.biliLoading) { s.biliShow = true; return; }
    s.biliShow = true;
    s.biliLoading = true;
    s.biliErr.clear();
    s.musicListScroll = 0;
    ++s.biliListGen;
    ExBiliListArg* a = new ExBiliListArg();
    a->hwnd = s.hwnd;
    a->gen = s.biliListGen;
    HANDLE th = CreateThread(nullptr, 0, ExBiliListThread, a, 0, nullptr);
    if (th) CloseHandle(th);
    else { delete a; s.biliLoading = false; s.biliErr = Tr(L"无法启动加载线程", L"Failed to start loader"); }
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}
void ExMusicPlayBili(St& s, int idx) {
    if (s.biliList.empty()) return;
    const int n = (int)s.biliList.size();
    idx = ((idx % n) + n) % n;
    const ExBiliSong song = s.biliList[idx];
    ExMusicCloseMci();
    s.musicPlaying = false;
    s.musicPosMs = 0;
    s.musicLenMs = 0;
    s.musicErr.clear();
    s.musicLrcTrack.clear();
    s.musicLrcMs.clear();
    s.musicLrcText.clear();
    s.musicArtTrack.clear();
    s.musicArt.reset();
    s.biliIdx = idx;
    s.biliPending = idx;
    ++s.biliGen;
    const int gen = s.biliGen;
    ExMusicEnsureVisible(s, idx);
    const std::wstring cache = ExMusicBiliCachePath(song.bvid);
    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (GetFileAttributesExW(cache.c_str(), GetFileExInfoStandard, &fad) &&
        (fad.nFileSizeHigh > 0 || fad.nFileSizeLow > 4096)) {
        s.biliPending = -1;
        ExMusicOpenFile(s, cache, true);
        if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    ExBiliTrackArg* a = new ExBiliTrackArg();
    a->hwnd = s.hwnd;
    a->idx = idx;
    a->gen = gen;
    a->bvid = song.bvid;
    a->cid = song.cid;
    HANDLE th = CreateThread(nullptr, 0, ExBiliTrackThread, a, 0, nullptr);
    if (th) CloseHandle(th);
    else { delete a; s.biliPending = -1; s.musicErr = Tr(L"无法启动加载线程", L"Failed to start loader"); }
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}
void ExHandleBiliListDone(St& s, void* lp) {
    ExBiliListPayload* r = (ExBiliListPayload*)lp;
    if (!r) return;
    if (r->gen != s.biliListGen) { delete r; return; }
    s.biliLoading = false;
    if (r->ok && !r->songs.empty()) {
        s.biliList = std::move(r->songs);
        s.biliLoaded = true;
        s.biliErr.clear();
        s.biliShow = true;
        s.musicListScroll = 0;
        delete r;
        ExMusicPlayBili(s, 0);
    } else {
        s.biliErr = r->err.empty() ? Tr(L"B站热门音乐加载失败", L"Failed to load Bilibili hot music") : r->err;
        delete r;
        if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
    }
}
void ExHandleBiliTrackDone(St& s, void* lp) {
    ExBiliTrackPayload* r = (ExBiliTrackPayload*)lp;
    if (!r) return;
    if (r->gen != s.biliGen || r->idx != s.biliPending) { delete r; return; }
    s.biliPending = -1;
    if (r->ok) {
        s.biliIdx = r->idx;
        s.musicErr.clear();
        ExMusicOpenFile(s, r->path, true);
    } else {
        s.musicErr = r->err.empty() ? Tr(L"B站音频获取失败", L"Failed to load Bilibili audio") : r->err;
    }
    delete r;
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}

bool ExMusicOpenFile(St& s, const std::wstring& path, bool autoplay) {
    ExMusicCloseMci();
    s.musicErr.clear();
    s.musicPlaying = false;
    s.musicPosMs = 0;
    s.musicLenMs = 0;
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        s.musicErr = Tr(L"文件不存在", L"File not found");
        return false;
    }
    std::wstring cmd = L"open \"" + path + L"\" alias " + kMusicAlias;
    MCIERROR e = mciSendStringW(cmd.c_str(), nullptr, 0, nullptr);
    if (e) {
        std::wstring low = path;
        for (auto& c : low) c = (wchar_t)towlower(c);
        const wchar_t* type = L"mpegvideo";
        if (low.size() >= 4 && low.substr(low.size() - 4) == L".wav") type = L"waveaudio";
        else if (low.size() >= 4 && low.substr(low.size() - 4) == L".mid") type = L"sequencer";
        cmd = L"open \"" + path + L"\" type " + type + L" alias " + kMusicAlias;
        e = mciSendStringW(cmd.c_str(), nullptr, 0, nullptr);
    }
    if (e) {
        wchar_t eb[160] = {};
        mciGetErrorStringW(e, eb, 160);
        s.musicErr = Tr(L"无法播放：", L"Cannot play: ") + std::wstring(eb);
        return false;
    }
    g_musicMciOpen = true;
    ExMusicApplyVolume(s);
    ExMusicQuery(s, s.musicPosMs, s.musicLenMs);
    if (autoplay) {
        ExMusicCmd(std::wstring(L"play ") + kMusicAlias);
        const std::wstring mode = ExMusicMode();
        s.musicPlaying = (mode == L"playing" || mode == L"not ready");
        ExMusicQuery(s, s.musicPosMs, s.musicLenMs);
    }
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
    return true;
}
bool ExMusicOpen(St& s, int idx, bool autoplay) {
    s.biliIdx = -1;
    s.biliPending = -1;
    ++s.biliGen;
    if (s.musicList.empty()) { s.musicIdx = -1; return false; }
    const int n = (int)s.musicList.size();
    idx = ((idx % n) + n) % n;
    s.musicIdx = idx;
    ExMusicEnsureVisible(s, idx);
    const std::wstring path = s.musicList[idx];
    ExMusicLoadLyrics(s, path);
    ExMusicLoadArt(s, path);
    return ExMusicOpenFile(s, path, autoplay);
}
void ExMusicAddFiles(St& s);
void ExMusicPoll(St& s) {
    if (!g_musicMciOpen) return;
    ExMusicQuery(s, s.musicPosMs, s.musicLenMs);
    if (s.musicPlaying) {
        const std::wstring mode = ExMusicMode();
        if (mode == L"stopped") {
            // 当前曲目播完：按播放模式处理
            if (ExMusicBiliCur(s)) {
                const int n = (int)s.biliList.size();
                const int cur = max(0, min(s.biliIdx, n - 1));
                if (s.musicLoop == 1) {
                    ExMusicPlayBili(s, cur);
                } else if (s.musicLoop == 2) {
                    ExMusicPlayBili(s, (cur + 1) % n);
                } else if (cur + 1 < n) {
                    ExMusicPlayBili(s, cur + 1);
                } else {
                    s.musicPlaying = false;
                    s.musicPosMs = s.musicLenMs;
                }
            } else if (s.musicList.empty()) {
                s.musicPlaying = false;
            } else if (s.musicLoop == 1) {
                // 单曲循环
                ExMusicOpen(s, max(0, s.musicIdx), true);
            } else {
                const int n = (int)s.musicList.size();
                const int cur = max(0, min(s.musicIdx, n - 1));
                if (s.musicLoop == 2) {
                    // 列表循环
                    ExMusicOpen(s, (cur + 1) % n, true);
                } else if (cur + 1 < n) {
                    // 顺序播放：继续下一首
                    ExMusicOpen(s, cur + 1, true);
                } else {
                    // 顺序播放：最后一首播完停止
                    s.musicPlaying = false;
                    s.musicPosMs = s.musicLenMs;
                }
            }
        }
    }
}
void ExMusicToggle(St& s) {
    if (s.biliPending >= 0) return;
    const bool biliCur = ExMusicBiliCur(s) != nullptr;
    if (biliCur && !g_musicMciOpen) { ExMusicPlayBili(s, s.biliIdx); return; }
    if (!biliCur) {
        if (s.musicList.empty()) {
            if (!s.biliList.empty()) { ExMusicPlayBili(s, 0); return; }
            ExMusicAddFiles(s); return;
        }
        if (s.musicIdx < 0) s.musicIdx = 0;
        if (!g_musicMciOpen) { ExMusicOpen(s, s.musicIdx, true); return; }
    }
    if (s.musicPlaying) {
        ExMusicCmd(std::wstring(L"pause ") + kMusicAlias);
        s.musicPlaying = false;
        ExMusicQuery(s, s.musicPosMs, s.musicLenMs);
    } else {
        const std::wstring mode = ExMusicMode();
        if (mode == L"stopped") {
            // 拖动进度条后（首次播放前）位置可能停在中间，从该位置开始播放；播完则从头重播
            int from = 0;
            if (s.musicLenMs > 0 && s.musicPosMs > 0 && s.musicPosMs < s.musicLenMs - 100) from = s.musicPosMs;
            wchar_t cmd[128];
            swprintf(cmd, 128, L"play %ls from %d", kMusicAlias, from);
            mciSendStringW(cmd, nullptr, 0, nullptr);
            const std::wstring m2 = ExMusicMode();
            if (m2 != L"paused" && m2 != L"playing") {
                // 某些设备无法直接 play from：先 seek 再 resume/play
                swprintf(cmd, 128, L"seek %ls to %d", kMusicAlias, from);
                mciSendStringW(cmd, nullptr, 0, nullptr);
                ExMusicCmd(std::wstring(L"resume ") + kMusicAlias);
                const std::wstring m3 = ExMusicMode();
                if (m3 != L"paused" && m3 != L"playing") ExMusicCmd(std::wstring(L"play ") + kMusicAlias);
            }
        } else {
            ExMusicCmd(std::wstring(L"resume ") + kMusicAlias);
            const std::wstring m2 = ExMusicMode();
            if (m2 != L"paused" && m2 != L"playing") {
                // 某些设备从 stopped 无法 resume：重新 play
                ExMusicCmd(std::wstring(L"play ") + kMusicAlias);
            }
        }
        s.musicPlaying = true;
        ExMusicQuery(s, s.musicPosMs, s.musicLenMs);
    }
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}
void ExMusicStep(St& s, int delta) {
    if (ExMusicBiliCur(s)) {
        const int n = (int)s.biliList.size();
        const int cur = max(0, min(s.biliIdx, n - 1));
        ExMusicPlayBili(s, (cur + delta % n + n) % n);
        return;
    }
    if (s.musicList.empty()) {
        if (!s.biliList.empty()) ExMusicPlayBili(s, 0);
        return;
    }
    const int n = (int)s.musicList.size();
    const int cur = (s.musicIdx < 0) ? 0 : s.musicIdx;
    ExMusicOpen(s, (cur + delta % n + n) % n, true);
}
int ExMusicSeekMsAtX(const St& s, int px) {
    if (s.musicLenMs <= 0) return 0;
    float x0 = 16.0f, x1 = (float)s.w - 16.0f;
    if (s.sizeLevel == 3) { x0 = 80.0f; x1 = 740.0f; }
    else if (s.sizeLevel == 2) { x0 = 150.0f; x1 = (float)s.w - 18.0f; }
    float frac = (px - x0) / max(1.0f, x1 - x0);
    frac = max(0.0f, min(1.0f, frac));
    return (int)(frac * s.musicLenMs);
}
void ExMusicCommitSeek(St& s, int ms) {
    if (!g_musicMciOpen || s.musicLenMs <= 0) return;
    ms = max(0, min(s.musicLenMs, ms));
    // 拖动/点击进度条后直接从目标位置开始播放（暂停状态也会开始播放）
    wchar_t cmd[128];
    swprintf(cmd, 128, L"play %ls from %d", kMusicAlias, ms);
    MCIERROR e = mciSendStringW(cmd, nullptr, 0, nullptr);
    if (e) {
        swprintf(cmd, 128, L"seek %ls to %d", kMusicAlias, ms);
        e = mciSendStringW(cmd, nullptr, 0, nullptr);
        if (!e) {
            swprintf(cmd, 128, L"play %ls", kMusicAlias);
            e = mciSendStringW(cmd, nullptr, 0, nullptr);
        }
    }
    const std::wstring mode = ExMusicMode();
    s.musicPlaying = (e == 0 && (mode == L"playing" || mode == L"paused" || mode == L"not ready"));
    s.musicPosMs = ms;
    s.musicSeekMs = ms;
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}
void ExMusicSeekAt(St& s, int px) {
    if (!g_musicMciOpen || s.musicLenMs <= 0) return;
    ExMusicCommitSeek(s, ExMusicSeekMsAtX(s, px));
}
void ExMusicSetVolume(St& s, int vol) {
    s.musicVol = max(0, min(100, vol));
    ExMusicApplyVolume(s);
    SaveIni();
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}
void ExMusicSaveList(const St& s) {
    std::string out;
    for (const auto& p : s.musicList) { out += WideToUtf8(p); out += "\n"; }
    ExWriteUtf8(g_cfgDir + kMusicPlaylistFile, out);
}
void ExMusicLoad(St& s) {
    if (s.musicLoaded) return;
    s.musicLoaded = true;
    std::vector<std::wstring> list;
    std::string txt;
    if (ExReadUtf8(g_cfgDir + kMusicPlaylistFile, txt)) {
        for (auto& line : ExLines(txt)) {
            if (!line.empty()) list.push_back(line);
        }
    }
    s.musicList = list;
    if (s.musicList.empty()) s.musicIdx = -1;
    else s.musicIdx = max(0, min(s.musicIdx, (int)s.musicList.size() - 1));
}
void ExMusicAddFiles(St& s) {
    std::vector<wchar_t> buf(65536, L'\0');
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = s.hwnd;
    ofn.lpstrFilter = L"音频文件 (*.mp3;*.wav;*.wma)\0*.mp3;*.wav;*.wma\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = (DWORD)buf.size();
    ofn.Flags = OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    ofn.lpstrTitle = Tr(L"添加音乐", L"Add Music");
    if (!GetOpenFileNameW(&ofn)) return;
    std::vector<std::wstring> add;
    const wchar_t* p = buf.data();
    const std::wstring first = p;
    p += first.size() + 1;
    if (*p == L'\0') {
        add.push_back(first);   // 只选了一个文件：缓冲区就是完整路径
    } else {
        std::wstring dir = first;
        if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir.push_back(L'\\');
        while (*p) {
            std::wstring name = p;
            add.push_back(dir + name);
            p += name.size() + 1;
        }
    }
    int firstNew = -1;
    for (const auto& f : add) {
        if (f.empty()) continue;
        bool dup = false;
        for (const auto& e : s.musicList) if (_wcsicmp(e.c_str(), f.c_str()) == 0) { dup = true; break; }
        if (dup) continue;
        if (firstNew < 0) firstNew = (int)s.musicList.size();
        s.musicList.push_back(f);
    }
    if (firstNew >= 0) {
        ExMusicSaveList(s);
        if (s.musicIdx < 0 || !g_musicMciOpen) {
            ExMusicOpen(s, firstNew, true);
        }
        SaveIni();
        if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
    }
}
void ExMusicScanFolder(const std::wstring& dir, std::vector<std::wstring>& out, int depth) {
    if ((int)out.size() >= 2000) return;
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) continue;
        std::wstring full = dir;
        if (!full.empty() && full.back() != L'\\') full += L"\\";
        full += fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < 2 && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) ExMusicScanFolder(full, out, depth + 1);
            continue;
        }
        std::wstring low = fd.cFileName;
        for (auto& c : low) c = (wchar_t)towlower(c);
        const bool audio = (low.size() > 4 && (low.substr(low.size() - 4) == L".mp3" || low.substr(low.size() - 4) == L".wav" || low.substr(low.size() - 4) == L".wma"));
        if (audio) out.push_back(full);
        if ((int)out.size() >= 2000) break;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
void ExMusicAddFolder(St& s) {
    BROWSEINFOW bi = {};
    bi.hwndOwner = s.hwnd;
    bi.lpszTitle = Tr(L"选择要添加音乐的文件夹（包含子文件夹）", L"Choose a folder with music (includes subfolders)");
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return;
    wchar_t folder[MAX_PATH] = {};
    const bool ok = SHGetPathFromIDListW(pidl, folder) != FALSE;
    CoTaskMemFree(pidl);
    if (!ok) return;
    std::vector<std::wstring> add;
    ExMusicScanFolder(folder, add, 0);
    if (add.empty()) {
        s.musicErr = Tr(L"该文件夹里没有找到 mp3 / wav / wma 音乐文件", L"No mp3 / wav / wma files found in this folder");
        if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    std::sort(add.begin(), add.end(), [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    int firstNew = -1;
    for (const auto& f : add) {
        bool dup = false;
        for (const auto& e : s.musicList) if (_wcsicmp(e.c_str(), f.c_str()) == 0) { dup = true; break; }
        if (dup) continue;
        if (firstNew < 0) firstNew = (int)s.musicList.size();
        s.musicList.push_back(f);
    }
    if (firstNew >= 0) {
        ExMusicSaveList(s);
        if (s.musicIdx < 0 || !g_musicMciOpen) ExMusicOpen(s, firstNew, true);
        SaveIni();
    }
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}
void ExMusicClear(St& s) {
    ExMusicCloseMci();
    s.musicPlaying = false;
    s.musicList.clear();
    s.musicIdx = -1;
    s.musicPosMs = 0;
    s.musicLenMs = 0;
    s.musicErr.clear();
    s.musicLrcTrack.clear();
    s.musicLrcMs.clear();
    s.musicLrcText.clear();
    s.musicArtTrack.clear();
    s.musicArt.reset();
    s.musicSeeking = false;
    s.musicSeekMs = 0;
    s.musicListScroll = 0;
    s.musicListScrolling = false;
    ++s.biliGen;
    ++s.biliListGen;
    s.biliIdx = -1;
    s.biliPending = -1;
    s.biliList.clear();
    s.biliLoaded = false;
    s.biliLoading = false;
    s.biliShow = false;
    s.biliErr.clear();
    ExMusicSaveList(s);
    SaveIni();
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ExMusicSetLoop(St& s, int loop) {
    s.musicLoop = max(0, min(2, loop));
    SaveIni();
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}
std::shared_ptr<Bitmap> ExMusicBitmapFromFile(const std::wstring& path) {
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return nullptr;
    auto b = std::make_shared<Bitmap>(path.c_str());
    if (!b || b->GetLastStatus() != Ok || b->GetWidth() == 0 || b->GetHeight() == 0) return nullptr;
    return b;
}
std::shared_ptr<Bitmap> ExMusicBitmapFromMem(const std::vector<unsigned char>& d) {
    if (d.empty()) return nullptr;
    IStream* stm = SHCreateMemStream(d.data(), (UINT)d.size());
    if (!stm) return nullptr;
    Bitmap* tmp = Bitmap::FromStream(stm, FALSE);
    std::shared_ptr<Bitmap> out;
    if (tmp && tmp->GetLastStatus() == Ok && tmp->GetWidth() > 0 && tmp->GetHeight() > 0) {
        Bitmap* clone = tmp->Clone(0, 0, tmp->GetWidth(), tmp->GetHeight(), PixelFormat32bppARGB);
        if (clone && clone->GetLastStatus() == Ok) {
            out.reset(clone, [](Bitmap* p) { delete p; });
        } else if (clone) {
            delete clone;
        }
    }
    if (tmp) delete tmp;
    stm->Release();
    return out;
}
// 从 MP3 的 ID3v2 标签里读取内嵌专辑封面（APIC 帧）
std::vector<unsigned char> ExMusicId3Image(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return {};
    std::wstring ext = path.substr(dot);
    for (auto& c : ext) c = (wchar_t)towlower(c);
    if (ext != L".mp3") return {};
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return {};
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    const long cap = min<long>(n, 4 * 1024 * 1024);
    if (cap < 10) { fclose(f); return {}; }
    std::vector<unsigned char> b((size_t)cap);
    fread(b.data(), 1, (size_t)cap, f);
    fclose(f);
    if (b[0] != 'I' || b[1] != 'D' || b[2] != '3') return {};
    const int ver = b[3];
    if (ver < 3 || ver > 4) return {};
    auto syn = [&](size_t o) -> size_t {
        return ((size_t)(b[o] & 0x7f) << 21) | ((size_t)(b[o + 1] & 0x7f) << 14) |
               ((size_t)(b[o + 2] & 0x7f) << 7) | (size_t)(b[o + 3] & 0x7f);
    };
    size_t tagEnd = 10 + syn(6);
    if (tagEnd > b.size()) tagEnd = b.size();
    size_t p = 10;
    while (p + 10 <= tagEnd) {
        if (b[p] == 0) break;
        const bool apic = (b[p] == 'A' && b[p + 1] == 'P' && b[p + 2] == 'I' && b[p + 3] == 'C');
        size_t sz = (ver == 4) ? syn(p + 4)
                               : (((size_t)b[p + 4] << 24) | ((size_t)b[p + 5] << 16) | ((size_t)b[p + 6] << 8) | (size_t)b[p + 7]);
        if (sz == 0 || p + 10 + sz > tagEnd) break;
        if (!apic) { p += 10 + sz; continue; }
        size_t q = p + 10, fe = p + 10 + sz;
        if (q + 4 >= fe) break;
        const unsigned char enc = b[q++];
        while (q < fe && b[q] != 0) ++q;   // MIME
        if (q >= fe) break;
        ++q;
        if (q >= fe) break;
        ++q;                                // picture type
        if (enc == 1 || enc == 2) {
            while (q + 1 < fe && !(b[q] == 0 && b[q + 1] == 0)) q += 2;
            q += 2;
        } else {
            while (q < fe && b[q] != 0) ++q;
            ++q;
        }
        if (q >= fe) break;
        size_t start = q;
        for (size_t i = q; i + 3 < fe; ++i) {
            if (b[i] == 0xFF && b[i + 1] == 0xD8 && b[i + 2] == 0xFF) { start = i; break; }
            if (b[i] == 0x89 && b[i + 1] == 0x50 && b[i + 2] == 0x4E && b[i + 3] == 0x47) { start = i; break; }
        }
        if (start >= fe) break;
        return std::vector<unsigned char>(b.begin() + start, b.begin() + fe);
    }
    return {};
}
void ExMusicLoadArt(St& s, const std::wstring& audioPath) {
    if (s.musicArtTrack == audioPath) return;
    s.musicArtTrack = audioPath;
    s.musicArt.reset();
    if (audioPath.empty()) return;
    const size_t sl = audioPath.find_last_of(L"\\/");
    size_t dot = audioPath.find_last_of(L'.');
    if (dot == std::wstring::npos || (sl != std::wstring::npos && dot < sl)) dot = audioPath.size();
    const std::wstring stem = audioPath.substr(0, dot);
    // 1) 同名图片（如 歌曲.jpg）
    for (const wchar_t* ex : { L".jpg", L".jpeg", L".png", L".bmp" }) {
        if ((s.musicArt = ExMusicBitmapFromFile(stem + ex))) return;
    }
    // 2) 文件夹封面
    if (sl != std::wstring::npos) {
        const std::wstring dir = audioPath.substr(0, sl + 1);
        for (const wchar_t* name : { L"cover.jpg", L"cover.png", L"folder.jpg", L"folder.png",
                                     L"album.jpg", L"album.png", L"Cover.jpg", L"Folder.jpg" }) {
            if ((s.musicArt = ExMusicBitmapFromFile(dir + name))) return;
        }
    }
    // 3) MP3 内嵌封面
    std::vector<unsigned char> img = ExMusicId3Image(audioPath);
    if (!img.empty()) s.musicArt = ExMusicBitmapFromMem(img);
}
void ExMusicDisc(Graphics& g, float cx, float cy, float r, const Color& ac, bool playing, float angleDeg, Bitmap* art) {
    if (art && art->GetLastStatus() == Ok && art->GetWidth() > 0 && art->GetHeight() > 0) {
        // 有专辑图片：显示并入圆形裁切，随播放旋转
        GraphicsState gs = g.Save();
        GraphicsPath clip;
        clip.AddEllipse(cx - r + 1.5f, cy - r + 1.5f, r * 2.0f - 3.0f, r * 2.0f - 3.0f);
        g.SetClip(&clip);
        g.TranslateTransform(cx, cy);
        g.RotateTransform(angleDeg);
        const float iw = (float)art->GetWidth(), ih = (float)art->GetHeight();
        const float side = r * 2.0f;
        const float sc = max(side / iw, side / ih);
        g.DrawImage(art, RectF(-iw * sc * 0.5f, -ih * sc * 0.5f, iw * sc, ih * sc));
        g.Restore(gs);
        SolidBrush gloss(Color(42, 255, 255, 255));
        g.FillPie(&gloss, cx - r + 1.5f, cy - r + 1.5f, r * 2.0f - 3.0f, r * 2.0f - 3.0f, angleDeg, 46.0f);
        Pen ring(ac, max(2.0f, r * 0.075f));
        g.DrawEllipse(&ring, cx - r + 2.0f, cy - r + 2.0f, r * 2.0f - 4.0f, r * 2.0f - 4.0f);
        SolidBrush hole(Color(255, 250, 250, 255));
        g.FillEllipse(&hole, cx - r * 0.17f, cy - r * 0.17f, r * 0.34f, r * 0.34f);
        SolidBrush dot(ac);
        g.FillEllipse(&dot, cx - r * 0.06f, cy - r * 0.06f, r * 0.12f, r * 0.12f);
        if (playing) {
            SolidBrush sp(ac);
            g.FillEllipse(&sp, cx + r * 0.32f, cy - r * 0.82f, r * 0.34f, r * 0.34f);
        }
        return;
    }
    SolidBrush outer(Color(255, 238, 240, 253));
    g.FillEllipse(&outer, cx - r, cy - r, r * 2.0f, r * 2.0f);
    // 旋转高光扇区（播放时角度变化，让光盘看起来在转）
    SolidBrush gloss(Color(76, 255, 255, 255));
    g.FillPie(&gloss, cx - r, cy - r, r * 2.0f, r * 2.0f, angleDeg, 54.0f);
    SolidBrush shade(Color(34, 90, 96, 150));
    g.FillPie(&shade, cx - r, cy - r, r * 2.0f, r * 2.0f, angleDeg + 180.0f, 40.0f);
    Pen ring(ac, max(2.0f, r * 0.075f));
    g.DrawEllipse(&ring, cx - r + 2.0f, cy - r + 2.0f, r * 2.0f - 4.0f, r * 2.0f - 4.0f);
    SolidBrush inner(Color(255, 250, 250, 255));
    g.FillEllipse(&inner, cx - r * 0.52f, cy - r * 0.52f, r * 1.04f, r * 1.04f);
    // 内圈旋转标记点（跟着角度转）
    const float rad = angleDeg * 3.14159265f / 180.0f;
    SolidBrush mark(ac);
    const float mx = cx + cosf(rad) * r * 0.36f, my = cy + sinf(rad) * r * 0.36f;
    const float mr = max(1.8f, r * 0.085f);
    g.FillEllipse(&mark, mx - mr, my - mr, mr * 2.0f, mr * 2.0f);
    // 外圈轮廓上的小高光点
    const float ox = cx + cosf(rad + 1.9f) * r * 0.78f, oy = cy + sinf(rad + 1.9f) * r * 0.78f;
    SolidBrush dot(ac);
    const float dr = max(3.0f, r * 0.16f);
    g.FillEllipse(&dot, ox - dr * 0.55f, oy - dr * 0.55f, dr * 1.1f, dr * 1.1f);
    // 旋转的唱纹短线
    Pen groove(Color(60, 100, 104, 226), max(1.2f, r * 0.045f));
    for (int i = 0; i < 3; ++i) {
        const float a = rad + (float)i * 2.094395f;
        const float r1 = r * 0.68f, r2 = r * 0.82f;
        g.DrawLine(&groove, cx + cosf(a) * r1, cy + sinf(a) * r1, cx + cosf(a) * r2, cy + sinf(a) * r2);
    }
    TextIn(g, L"♪", RectF(cx - r, cy - r - r * 0.16f, r * 2.0f, r * 2.0f), max(11.0f, r * 0.62f),
           Color(230, 100, 104, 226), 1, 1, 1);
    if (playing) {
        SolidBrush sp(ac);
        g.FillEllipse(&sp, cx + r * 0.32f, cy - r * 0.82f, r * 0.34f, r * 0.34f);
    }
}
void PaintMusic(Graphics& g, St& s, int w, int h) {
    const Color ac(255, 100, 104, 226), ink(255, 36, 40, 62), sub(255, 140, 146, 168);
    const Color soft(255, 244, 245, 253), white(255, 255, 255, 255);
    ExExtraCard(g, w, h, ac);
    const int lv = s.sizeLevel;
    const int posUi = (s.musicSeeking && s.musicLenMs > 0) ? s.musicSeekMs : s.musicPosMs;
    const float prog = (s.musicLenMs > 0) ? max(0.0f, min(1.0f, (float)posUi / (float)s.musicLenMs)) : 0.0f;
    std::wstring title = ExMusicCurTitle(s);
    const bool biliCur = ExMusicBiliCur(s) != nullptr;
    std::wstring state;
    if (!s.musicErr.empty()) state = s.musicErr;
    else if (s.biliPending >= 0) state = Tr(L"正在加载 B站音源…", L"Loading Bilibili audio…");
    else if (s.biliIdx >= 0 && !biliCur) state = Tr(L"正在加载 B站音源…", L"Loading Bilibili audio…");
    else if (!biliCur && s.musicList.empty()) state = Tr(L"点击添加音乐 / B站热门", L"Add music / Bili Hot");
    else if (s.musicPlaying) state = Tr(L"正在播放", L"Now playing");
    else state = Tr(L"已暂停", L"Paused");
    const int lrcCur = ExMusicLyricIndex(s);
    std::wstring lrcLine, lrcNext;
    if (!s.musicLrcText.empty()) {
        const int li = (lrcCur >= 0) ? lrcCur : 0;
        lrcLine = s.musicLrcText[li];
        if (lrcCur >= 0 && lrcCur + 1 < (int)s.musicLrcText.size()) lrcNext = s.musicLrcText[lrcCur + 1];
    }

    if (lv == 0) {
        ExMusicDisc(g, 36.0f, 45.0f, 21.0f, ac, s.musicPlaying, s.musicSpin, s.musicArt.get());
        TextIn(g, title, RectF(66.0f, 14.0f, (float)w - 126.0f, 20.0f), 12.5f, ink, 1, 0, 0);
        TextIn(g, state, RectF(66.0f, 36.0f, (float)w - 122.0f, 18.0f), 10.0f,
               s.musicErr.empty() ? ac : Color(255, 214, 76, 76), 0, 0, 0);
        FillRound(g, (float)w - 36.0f, 8.0f, 26.0f, 22.0f, 7.0f, soft);
        TextIn(g, L"+", RectF((float)w - 36.0f, 7.0f, 26.0f, 22.0f), 14.0f, ac, 1, 1, 1);
        SolidBrush pb(ac);
        g.FillEllipse(&pb, (float)w - 50.0f, 34.0f, 32.0f, 32.0f);
        TextIn(g, s.musicPlaying ? L"||" : L"▶", RectF((float)w - 50.0f, 33.0f, 32.0f, 32.0f),
               s.musicPlaying ? 13.0f : 14.0f, white, 1, 1, 1);
        FillRound(g, 16.0f, 75.0f, (float)w - 32.0f, 4.0f, 2.0f, soft);
        if (prog > 0.001f) FillRound(g, 16.0f, 75.0f, max(4.0f, ((float)w - 32.0f) * prog), 4.0f, 2.0f, ac);
        return;
    }
    if (lv == 1) {
        ExMusicDisc(g, 42.0f, 60.0f, 25.0f, ac, s.musicPlaying, s.musicSpin, s.musicArt.get());
        TextIn(g, title, RectF(78.0f, 32.0f, (float)w - 100.0f, 22.0f), 12.5f, ink, 1, 0, 0);
        TextIn(g, lrcLine.empty() ? state : lrcLine, RectF(78.0f, 54.0f, (float)w - 100.0f, 18.0f), 10.0f,
               !s.musicErr.empty() ? Color(255, 214, 76, 76) : (lrcLine.empty() ? ac : ink), lrcLine.empty() ? 0 : 1, 0, 0);
        FillRound(g, 16.0f, 100.0f, (float)w - 32.0f, 5.0f, 2.5f, soft);
        TextIn(g, L"+", RectF((float)w - 36.0f, 7.0f, 28.0f, 24.0f), 14.0f, ac, 1, 1, 1);
        if (prog > 0.001f) FillRound(g, 16.0f, 100.0f, max(5.0f, ((float)w - 32.0f) * prog), 5.0f, 2.5f, ac);
        TextIn(g, ExMusicTime(posUi), RectF(16.0f, 108.0f, 70.0f, 14.0f), 9.0f, sub, 0, 0, 0);
        TextIn(g, ExMusicTime(s.musicLenMs), RectF((float)w - 86.0f, 108.0f, 70.0f, 14.0f), 9.0f, sub, 0, 2, 0);
        FillRound(g, 20.0f, 132.0f, 48.0f, 36.0f, 10.0f, soft);
        TextIn(g, L"◀◀", RectF(20.0f, 132.0f, 48.0f, 36.0f), 12.0f, ink, 1, 1, 1);
        FillRound(g, 80.0f, 126.0f, 50.0f, 46.0f, 14.0f, ac);
        TextIn(g, s.musicPlaying ? L"||" : L"▶", RectF(80.0f, 125.0f, 50.0f, 46.0f),
               s.musicPlaying ? 15.0f : 17.0f, white, 1, 1, 1);
        FillRound(g, 142.0f, 132.0f, 48.0f, 36.0f, 10.0f, soft);
        TextIn(g, L"▶▶", RectF(142.0f, 132.0f, 48.0f, 36.0f), 12.0f, ink, 1, 1, 1);
        return;
    }
    if (lv == 2) {
        ExMusicDisc(g, 86.0f, 96.0f, 46.0f, ac, s.musicPlaying, s.musicSpin, s.musicArt.get());
        TextIn(g, title, RectF(150.0f, 32.0f, (float)w - 256.0f, 28.0f), 17.0f, ink, 1, 0, 0);
        TextIn(g, lrcLine.empty() ? state : lrcLine, RectF(150.0f, 64.0f, (float)w - 256.0f, 20.0f), 11.0f,
               !s.musicErr.empty() ? Color(255, 214, 76, 76) : (lrcLine.empty() ? ac : ink), lrcLine.empty() ? 0 : 1, 0, 0);
        FillRound(g, (float)w - 94.0f, 16.0f, 76.0f, 30.0f, 9.0f, soft);
        TextIn(g, Tr(L"＋ 添加", L"+ Add"), RectF((float)w - 94.0f, 16.0f, 76.0f, 30.0f), 11.0f, ac, 1, 1, 1);
        TextIn(g, ExMusicTime(posUi) + L" / " + ExMusicTime(s.musicLenMs),
               RectF((float)w - 152.0f, 92.0f, 134.0f, 18.0f), 10.0f, sub, 0, 2, 0);
        FillRound(g, 150.0f, 112.0f, (float)w - 168.0f, 6.0f, 3.0f, soft);
        if (prog > 0.001f) FillRound(g, 150.0f, 112.0f, max(6.0f, ((float)w - 168.0f) * prog), 6.0f, 3.0f, ac);
        FillRound(g, 150.0f, 132.0f, 56.0f, 40.0f, 11.0f, soft);
        TextIn(g, L"◀◀", RectF(150.0f, 132.0f, 56.0f, 40.0f), 13.0f, ink, 1, 1, 1);
        FillRound(g, 214.0f, 126.0f, 60.0f, 50.0f, 15.0f, ac);
        TextIn(g, s.musicPlaying ? L"||" : L"▶", RectF(214.0f, 125.0f, 60.0f, 50.0f),
               s.musicPlaying ? 17.0f : 19.0f, white, 1, 1, 1);
        FillRound(g, 282.0f, 132.0f, 56.0f, 40.0f, 11.0f, soft);
        TextIn(g, L"▶▶", RectF(282.0f, 132.0f, 56.0f, 40.0f), 13.0f, ink, 1, 1, 1);
        return;
    }
    // ---- 展开面板（1024 × 640）
    // 顶部只保留一个精致音符图标（其余留白作为拖动区域），右上角保留关闭按钮
    {
        const float bx = 30.0f, by = 20.0f, bs = 42.0f;
        // 柔和投影
        FillRound(g, bx + 1.0f, by + 3.0f, bs, bs, 13.0f, Color(28, 64, 104, 220));
        LinearGradientBrush hb(PointF(bx, by), PointF(bx + bs, by + bs), Color(255, 118, 150, 252), Color(255, 78, 106, 236));
        GraphicsPath hp;
        RoundPath(hp, bx, by, bs, bs, 13.0f);
        g.FillPath(&hb, &hp);
        StrokeRound(g, bx + 0.5f, by + 0.5f, bs - 1.0f, bs - 1.0f, 13.0f, Color(80, 255, 255, 255));
        // 白色双八分音符
        SolidBrush wb(Color(255, 255, 255, 255));
        g.FillEllipse(&wb, bx + 9.0f, by + 25.0f, 9.5f, 7.0f);
        g.FillEllipse(&wb, bx + 23.5f, by + 21.0f, 9.5f, 7.0f);
        Pen stem(Color(255, 255, 255, 255), 2.1f);
        stem.SetStartCap(LineCapRound); stem.SetEndCap(LineCapRound);
        g.DrawLine(&stem, bx + 17.8f, by + 28.2f, bx + 17.8f, by + 13.0f);
        g.DrawLine(&stem, bx + 32.3f, by + 24.2f, bx + 32.3f, by + 9.5f);
        g.DrawLine(&stem, bx + 17.8f, by + 13.0f, bx + 32.3f, by + 9.5f);
        // 顶部右侧操作按钮：B站热门 / 添加文件夹 / 添加音乐 / 清空列表
        const float ay = 20.0f, asz = 42.0f;
        // B站热门：粉色渐变主按钮，拉取 BILIBILI 音乐区热门榜单并播放
        {
            const float x = (float)w - 312.0f, bw = 88.0f;
            const bool hot = (s.hotKey == 15), prs = (s.pressKey == 15);
            LinearGradientBrush hb(PointF(x, ay), PointF(x + bw, ay + asz),
                                   prs ? Color(255, 232, 88, 132) : (hot ? Color(255, 255, 132, 170) : Color(255, 251, 114, 153)),
                                   prs ? Color(255, 214, 64, 112) : (hot ? Color(255, 244, 100, 142) : Color(255, 237, 84, 128)));
            GraphicsPath bp;
            RoundPath(bp, x, ay, bw, asz, 13.0f);
            g.FillPath(&hb, &bp);
            StrokeRound(g, x + 0.5f, ay + 0.5f, bw - 1.0f, asz - 1.0f, 13.0f, Color(70, 255, 255, 255));
            const wchar_t* lbl = s.biliLoading ? Tr(L"加载中…", L"Loading…") : Tr(L"B站热门", L"Bili Hot");
            TextIn(g, lbl, RectF(x, ay - 1.0f, bw, asz), s.biliLoading ? 10.5f : 12.0f, Color(255, 255, 255, 255), 1, 1, 1);
        }
        // 添加文件夹：浅色圆角底 + 蓝色文件夹加号
        {
            const float x = (float)w - 210.0f;
            const bool hot = (s.hotKey == 9), prs = (s.pressKey == 9);
            FillRound(g, x, ay, asz, asz, 13.0f, prs ? Color(255, 222, 232, 255) : (hot ? Color(255, 232, 240, 255) : Color(255, 243, 246, 252)));
            StrokeRound(g, x + 0.5f, ay + 0.5f, asz - 1.0f, asz - 1.0f, 13.0f, hot ? Color(210, 92, 128, 246) : Color(140, 200, 212, 242));
            Pen fp(ac, 1.7f);
            fp.SetStartCap(LineCapRound); fp.SetEndCap(LineCapRound); fp.SetLineJoin(LineJoinRound);
            const float fx = x + 10.0f, fy = ay + 13.0f;
            g.DrawLine(&fp, fx, fy + 2.0f, fx + 5.5f, fy + 2.0f);
            g.DrawLine(&fp, fx + 5.5f, fy + 2.0f, fx + 7.8f, fy + 4.3f);
            g.DrawLine(&fp, fx + 7.8f, fy + 4.3f, fx + 16.0f, fy + 4.3f);
            g.DrawLine(&fp, fx + 16.0f, fy + 4.3f, fx + 16.0f, fy + 14.5f);
            g.DrawLine(&fp, fx + 16.0f, fy + 14.5f, fx, fy + 14.5f);
            g.DrawLine(&fp, fx, fy + 14.5f, fx, fy + 2.0f);
            FillCircle(g, fx + 16.0f, fy + 14.0f, 6.4f, ac);
            Pen xp(Color(255, 255, 255, 255), 1.6f);
            xp.SetStartCap(LineCapRound); xp.SetEndCap(LineCapRound);
            g.DrawLine(&xp, fx + 13.2f, fy + 14.0f, fx + 18.8f, fy + 14.0f);
            g.DrawLine(&xp, fx + 16.0f, fy + 11.2f, fx + 16.0f, fy + 16.8f);
        }
        // 添加音乐：渐变主按钮 + 白色音符与加号角标
        {
            const float x = (float)w - 158.0f;
            const bool hot = (s.hotKey == 7), prs = (s.pressKey == 7);
            LinearGradientBrush bb(PointF(x, ay), PointF(x, ay + asz),
                                   prs ? Color(255, 72, 100, 224) : (hot ? Color(255, 116, 148, 252) : Color(255, 92, 130, 248)),
                                   prs ? Color(255, 58, 86, 206) : (hot ? Color(255, 84, 112, 238) : Color(255, 68, 100, 230)));
            GraphicsPath bp;
            RoundPath(bp, x, ay, asz, asz, 13.0f);
            g.FillPath(&bb, &bp);
            StrokeRound(g, x + 0.5f, ay + 0.5f, asz - 1.0f, asz - 1.0f, 13.0f, Color(70, 255, 255, 255));
            SolidBrush wb(Color(255, 255, 255, 255));
            g.FillEllipse(&wb, x + 12.5f, ay + 22.0f, 8.5f, 6.5f);
            Pen stem(Color(255, 255, 255, 255), 2.0f);
            stem.SetStartCap(LineCapRound); stem.SetEndCap(LineCapRound);
            g.DrawLine(&stem, x + 20.0f, ay + 25.0f, x + 20.0f, ay + 11.0f);
            g.DrawLine(&stem, x + 20.0f, ay + 11.0f, x + 26.5f, ay + 13.5f);
            FillCircle(g, x + 31.0f, ay + 10.5f, 7.0f, Color(255, 255, 255, 255));
            Pen xp(ac, 1.8f);
            xp.SetStartCap(LineCapRound); xp.SetEndCap(LineCapRound);
            g.DrawLine(&xp, x + 28.0f, ay + 10.5f, x + 34.0f, ay + 10.5f);
            g.DrawLine(&xp, x + 31.0f, ay + 7.5f, x + 31.0f, ay + 13.5f);
        }
        // 清空列表：垃圾桶图标（危险操作，悬停变红）
        {
            const float x = (float)w - 106.0f;
            const bool hot = (s.hotKey == 8), prs = (s.pressKey == 8);
            FillRound(g, x, ay, asz, asz, 13.0f, prs ? Color(255, 255, 224, 227) : (hot ? Color(255, 255, 240, 242) : Color(255, 246, 247, 251)));
            StrokeRound(g, x + 0.5f, ay + 0.5f, asz - 1.0f, asz - 1.0f, 13.0f, hot ? Color(170, 240, 120, 128) : Color(130, 228, 232, 240));
            const Color dc = hot ? Color(255, 224, 72, 82) : Color(255, 130, 136, 148);
            Pen tp(dc, 1.7f);
            tp.SetStartCap(LineCapRound); tp.SetEndCap(LineCapRound); tp.SetLineJoin(LineJoinRound);
            const float tx = x + 14.5f, ty = ay + 12.5f;
            g.DrawLine(&tp, tx, ty + 3.5f, tx + 13.0f, ty + 3.5f);
            g.DrawLine(&tp, tx + 4.8f, ty + 3.5f, tx + 4.8f, ty + 1.2f);
            g.DrawLine(&tp, tx + 4.8f, ty + 1.2f, tx + 8.2f, ty + 1.2f);
            g.DrawLine(&tp, tx + 8.2f, ty + 1.2f, tx + 8.2f, ty + 3.5f);
            g.DrawLine(&tp, tx + 2.2f, ty + 3.5f, tx + 3.0f, ty + 16.5f);
            g.DrawLine(&tp, tx + 3.0f, ty + 16.5f, tx + 10.0f, ty + 16.5f);
            g.DrawLine(&tp, tx + 10.0f, ty + 16.5f, tx + 10.8f, ty + 3.5f);
            g.DrawLine(&tp, tx + 4.9f, ty + 6.8f, tx + 5.3f, ty + 13.8f);
            g.DrawLine(&tp, tx + 8.1f, ty + 6.8f, tx + 7.7f, ty + 13.8f);
        }
        // 顶部图标悬停提示文字
        {
            const wchar_t* tip = nullptr;
            float cx = 0.0f;
            if (s.hotKey == 15) { tip = Tr(L"BILIBILI 热门音乐", L"Bilibili Hot Music"); cx = (float)w - 312.0f + 44.0f; }
            else if (s.hotKey == 9) { tip = Tr(L"添加文件夹", L"Add Folder"); cx = (float)w - 210.0f + asz * 0.5f; }
            else if (s.hotKey == 7) { tip = Tr(L"添加音乐", L"Add Music"); cx = (float)w - 158.0f + asz * 0.5f; }
            else if (s.hotKey == 8) { tip = Tr(L"清空列表", L"Clear List"); cx = (float)w - 106.0f + asz * 0.5f; }
            if (tip) {
                const float tw = (s.hotKey == 15) ? 136.0f : 88.0f, th = 28.0f, ty = 72.0f;
                float tx = cx - tw * 0.5f;
                if (tx + tw > (float)w - 12.0f) tx = (float)w - 12.0f - tw;
                if (tx < 12.0f) tx = 12.0f;
                SolidBrush tb(Color(238, 42, 48, 72));
                PointF tri[3] = { PointF(cx - 5.5f, ty + 0.5f), PointF(cx + 5.5f, ty + 0.5f), PointF(cx, ty - 5.0f) };
                g.FillPolygon(&tb, tri, 3);
                FillRound(g, tx, ty, tw, th, 9.0f, Color(238, 42, 48, 72));
                TextIn(g, tip, RectF(tx, ty, tw, th), 12.0f, Color(255, 255, 255, 255), 1, 1, 1);
            }
        }
        // 右上角关闭
        ExCloseX(g, w, 0, Color(255, 120, 128, 152));
    }
    ExMusicDisc(g, 158.0f, 238.0f, 88.0f, ac, s.musicPlaying, s.musicSpin, s.musicArt.get());
    TextIn(g, title, RectF(284.0f, 168.0f, 460.0f, 48.0f), 28.0f, ink, 1, 0, 0);
    std::wstring subline;
    if (!s.musicErr.empty()) subline = s.musicErr;
    else if (s.biliPending >= 0) subline = Tr(L"正在加载 B站热门音源，请稍候…", L"Loading hot audio from Bilibili…");
    else if (biliCur) subline = state + Tr(L" · BILIBILI 热歌 · 第 ", L" · Bilibili Hot · Track ") +
                                std::to_wstring(s.biliIdx + 1) + L" / " + std::to_wstring((int)s.biliList.size());
    else if (s.musicList.empty()) subline = Tr(L"还没有歌曲，点右上角「B站热门」听热门音乐，或点添加音乐选本地文件",
                                               L"No tracks yet. Click Bili Hot at top-right for trending music, or Add Music for local files.");
    else subline = state + Tr(L" · 第 ", L" · Track ") + std::to_wstring(max(0, s.musicIdx) + 1) + L" / " + std::to_wstring((int)s.musicList.size());
    TextIn(g, subline, RectF(286.0f, 226.0f, 460.0f, 26.0f), 13.0f,
           s.musicErr.empty() ? sub : Color(255, 214, 76, 76), 0, 0, 0);
    if (biliCur) {
        TextIn(g, L"BILIBILI · " + (s.biliList[s.biliIdx].owner.empty() ? std::wstring(Tr(L"热门音乐", L"Hot Music")) : s.biliList[s.biliIdx].owner),
               RectF(286.0f, 256.0f, 460.0f, 18.0f), 10.5f, Color(255, 170, 176, 196), 0, 0, 0);
    } else if (!s.musicList.empty()) {
        const int ci = max(0, min(s.musicIdx, (int)s.musicList.size() - 1));
        TextIn(g, s.musicList[ci], RectF(286.0f, 256.0f, 460.0f, 18.0f), 10.5f, Color(255, 170, 176, 196), 0, 0, 0);
    }
    // 歌词（自动关联同名 .lrc）：当前句高亮 + 下一句
    if (!s.musicLrcText.empty()) {
        TextIn(g, lrcLine, RectF(286.0f, 280.0f, 456.0f, 24.0f), 15.5f, ac, 1, 0, 1);
        if (!lrcNext.empty()) TextIn(g, lrcNext, RectF(286.0f, 306.0f, 456.0f, 20.0f), 12.0f, sub, 0, 0, 1);
    } else if (!biliCur && !s.musicList.empty() && s.musicErr.empty()) {
        TextIn(g, Tr(L"未找到歌词（放一个同名 .lrc 文件即可自动显示）", L"No lyrics found (put a same-name .lrc beside the audio file)"),
               RectF(286.0f, 286.0f, 456.0f, 20.0f), 11.0f, Color(255, 176, 182, 202), 0, 0, 1);
    }
    // 进度条
    FillRound(g, 80.0f, 344.0f, 660.0f, 8.0f, 4.0f, soft);
    if (prog > 0.001f) FillRound(g, 80.0f, 344.0f, max(8.0f, 660.0f * prog), 8.0f, 4.0f, ac);
    SolidBrush knob(ac);
    g.FillEllipse(&knob, 80.0f + 660.0f * prog - 7.0f, 341.0f, 14.0f, 14.0f);
    TextIn(g, ExMusicTime(posUi), RectF(80.0f, 360.0f, 80.0f, 20.0f), 11.5f, sub, 0, 0, 0);
    TextIn(g, ExMusicTime(s.musicLenMs), RectF(660.0f, 360.0f, 80.0f, 20.0f), 11.5f, sub, 0, 2, 0);
    // 播放控制（下移，给进度条时间行留出足够间距）
    FillRound(g, 270.0f, 412.0f, 72.0f, 52.0f, 14.0f, soft);
    TextIn(g, L"◀◀", RectF(270.0f, 412.0f, 72.0f, 52.0f), 16.0f, ink, 1, 1, 1);
    FillRound(g, 360.0f, 400.0f, 88.0f, 72.0f, 22.0f, ac);
    TextIn(g, s.musicPlaying ? L"||" : L"▶", RectF(360.0f, 398.0f, 88.0f, 72.0f),
           s.musicPlaying ? 23.0f : 26.0f, white, 1, 1, 1);
    FillRound(g, 466.0f, 412.0f, 72.0f, 52.0f, 14.0f, soft);
    TextIn(g, L"▶▶", RectF(466.0f, 412.0f, 72.0f, 52.0f), 16.0f, ink, 1, 1, 1);
    // 音量：整组白色胶囊（圆形 −/+ 按钮 + 渐变滑杆 + 紫色滑块 + 百分比徽标）
    {
        const bool hm = (s.hotKey == 5), pm = (s.pressKey == 5);
        const bool hp = (s.hotKey == 6), pp = (s.pressKey == 6);
        FillRound(g, 72.0f, 548.0f, 382.0f, 44.0f, 22.0f, Color(255, 248, 249, 253));
        StrokeRound(g, 72.5f, 548.5f, 381.0f, 43.0f, 22.0f, Color(120, 228, 232, 242));
        TextIn(g, Tr(L"音量", L"Volume"), RectF(88.0f, 556.0f, 48.0f, 28.0f), 12.5f, ink, 0, 0, 1);
        auto vbtn = [&](float cx, float cy, bool plus, bool hot, bool prs) {
            FillCircle(g, cx, cy, 15.5f, Color(255, 255, 255, 255));
            if (hot || prs) FillCircle(g, cx, cy, 15.5f, plus ? Color(255, 230, 236, 255) : Color(255, 240, 234, 248));
            Pen pen(prs ? Color(255, 104, 110, 126) : (hot ? ac : Color(255, 106, 112, 128)), 1.8f);
            pen.SetStartCap(LineCapRound);
            pen.SetEndCap(LineCapRound);
            g.DrawLine(&pen, cx - 4.5f, cy, cx + 4.5f, cy);
            if (plus) g.DrawLine(&pen, cx, cy - 4.5f, cx, cy + 4.5f);
        };
        vbtn(158.0f, 570.0f, false, hm, pm);
        vbtn(368.0f, 570.0f, true, hp, pp);
        FillRound(g, 186.0f, 567.0f, 156.0f, 6.0f, 3.0f, Color(255, 230, 233, 243));
        const float vf = max(0.0f, min(1.0f, (float)s.musicVol / 100.0f));
        if (vf > 0.004f) {
            LinearGradientBrush vb(PointF(186.0f, 0.0f), PointF(342.0f, 0.0f), Color(255, 124, 152, 252), ac);
            GraphicsPath vp;
            RoundPath(vp, 186.0f, 567.0f, max(6.0f, 156.0f * vf), 6.0f, 3.0f);
            g.FillPath(&vb, &vp);
        }
        const float kx = 186.0f + 156.0f * vf;
        FillCircle(g, kx, 570.0f, 9.5f, Color(48, 64, 124, 236));
        FillCircle(g, kx, 570.0f, 7.5f, Color(255, 255, 255, 255));
        FillCircle(g, kx, 570.0f, 4.5f, ac);
        const std::wstring vt = std::to_wstring(s.musicVol) + L"%";
        FillRound(g, 396.0f, 555.0f, 44.0f, 30.0f, 15.0f, Color(255, 235, 240, 254));
        TextIn(g, vt, RectF(396.0f, 555.0f, 44.0f, 29.0f), 11.5f, ac, 1, 1, 1);
    }
    // 播放模式：一体化分段胶囊 + 图标，当前模式渐变高亮
    {
        static const wchar_t* kLoopZh[3] = { L"顺序播放", L"单曲循环", L"列表循环" };
        static const wchar_t* kLoopEn[3] = { L"Sequential", L"Repeat One", L"Repeat All" };
        FillRound(g, 462.0f, 548.0f, 288.0f, 44.0f, 22.0f, Color(255, 238, 240, 248));
        StrokeRound(g, 462.5f, 548.5f, 287.0f, 43.0f, 22.0f, Color(120, 224, 228, 240));
        for (int i = 0; i < 3; ++i) {
            const float bx = 470.0f + i * 92.0f, by = 552.0f, bw = 86.0f, bh = 36.0f;
            const bool on = (s.musicLoop == i);
            const bool hot = (s.hotKey == 10 + i), prs = (s.pressKey == 10 + i);
            if (on) {
                LinearGradientBrush sb(PointF(bx, by), PointF(bx, by + bh),
                                       prs ? Color(255, 76, 104, 232) : (hot ? Color(255, 118, 148, 252) : Color(255, 94, 130, 248)),
                                       prs ? Color(255, 62, 88, 212) : (hot ? Color(255, 86, 114, 238) : Color(255, 74, 104, 228)));
                GraphicsPath sp;
                RoundPath(sp, bx, by, bw, bh, 18.0f);
                g.FillPath(&sb, &sp);
            } else if (hot || prs) {
                FillRound(g, bx, by, bw, bh, 18.0f, Color(255, 255, 255, 255));
            }
            const Color tc = on ? Color(255, 255, 255, 255) : (hot ? ac : Color(255, 80, 86, 102));
            Pen ip(tc, 1.6f);
            ip.SetStartCap(LineCapRound);
            ip.SetEndCap(LineCapRound);
            const float ix = bx + 12.0f, iy = by + 12.5f;
            if (i == 0) {
                // 顺序：三行列表 + 箭头
                g.DrawLine(&ip, ix, iy + 0.0f, ix + 8.5f, iy + 0.0f);
                g.DrawLine(&ip, ix, iy + 4.0f, ix + 6.5f, iy + 4.0f);
                g.DrawLine(&ip, ix, iy + 8.0f, ix + 8.5f, iy + 8.0f);
                g.DrawLine(&ip, ix + 8.0f, iy + 5.8f, ix + 10.5f, iy + 8.0f);
                g.DrawLine(&ip, ix + 10.5f, iy + 8.0f, ix + 8.0f, iy + 10.2f);
            } else {
                // 循环：弧形箭头；单曲循环中间加「1」
                g.DrawArc(&ip, ix, iy, 10.5f, 10.0f, 30.0f, 290.0f);
                g.DrawLine(&ip, ix + 2.0f, iy + 0.4f, ix + 0.2f, iy + 0.4f);
                g.DrawLine(&ip, ix + 0.2f, iy + 0.4f, ix + 0.9f, iy + 2.2f);
                if (i == 1) TextIn(g, L"1", RectF(ix + 2.2f, iy - 0.8f, 8.0f, 11.0f), 7.2f, tc, 1, 1, 1);
            }
            TextIn(g, Tr(kLoopZh[i], kLoopEn[i]), RectF(bx + 22.0f, by - 1.0f, bw - 24.0f, bh), 11.2f, tc, on ? 1 : 0, 1, 1);
        }
    }
    // 右侧：播放列表 / B站热门 双标签
    FillRound(g, 780.0f, 112.0f, 216.0f, 496.0f, 16.0f, Color(255, 247, 248, 253));
    {
        const float ty = 123.0f, th = 30.0f;
        const wchar_t* tabs[2] = { Tr(L"播放列表", L"Playlist"), Tr(L"B站热歌", L"Bili Hot") };
        for (int t = 0; t < 2; ++t) {
            const float tx = 790.0f + t * 98.0f, tw = t == 0 ? 92.0f : 96.0f;
            const bool on = ((t == 1) == s.biliShow);
            const bool hot = (s.hotKey == (t == 0 ? 16 : 17)), prs = (s.pressKey == (t == 0 ? 16 : 17));
            if (on) FillRound(g, tx, ty, tw, th, 10.0f, ac);
            else FillRound(g, tx, ty, tw, th, 10.0f, (hot || prs) ? Color(255, 235, 238, 250) : Color(255, 240, 242, 249));
            TextIn(g, tabs[t], RectF(tx, ty - 1.0f, tw, th), 12.0f, on ? white : (hot ? ac : Color(255, 104, 110, 130)), on ? 1 : 0, 1, 1);
        }
    }
    if (s.biliShow) {
        const int total = (int)s.biliList.size();
        if (s.biliLoading && total == 0) {
            TextIn(g, Tr(L"正在加载\nB站热门音乐…", L"Loading\nBilibili hot music…"),
                   RectF(798.0f, 250.0f, 184.0f, 100.0f), 13.0f, ac, 1, 1, 1);
        } else if (!s.biliErr.empty() && total == 0) {
            TextIn(g, s.biliErr, RectF(798.0f, 226.0f, 184.0f, 130.0f), 12.0f, Color(255, 214, 76, 76), 0, 1, 1);
        } else if (total == 0) {
            TextIn(g, Tr(L"点击右上角 B站热门\n播放热门音乐", L"Click Bili Hot at top-right\nto play trending music"),
                   RectF(798.0f, 250.0f, 184.0f, 100.0f), 13.0f, sub, 0, 1, 1);
        } else {
            const int start = ExMusicScrollTop(s);
            const int maxSc = ExMusicListMaxScroll(s);
            const int numDigits = (int)std::to_wstring(total).size();
            const float numW = max(24.0f, (float)numDigits * 8.0f + 4.0f);
            const float titleX = 798.0f + numW + 2.0f;
            const float titleW = 954.0f - titleX;
            for (int r = 0; r < kMusicListRows; ++r) {
                const int idx = start + r;
                if (idx >= total) break;
                const float ry = kMusicListY + r * 48.0f;
                const bool cur = (idx == s.biliIdx);
                const bool pending = (idx == s.biliPending);
                if (cur) FillRound(g, 790.0f, ry, 184.0f, 42.0f, 10.0f, Color(255, 234, 236, 253));
                TextIn(g, std::to_wstring(idx + 1), RectF(798.0f, ry, numW, 42.0f), 11.0f, cur ? ac : sub, 1, 0, 1);
                TextIn(g, s.biliList[idx].title, RectF(titleX, ry + 1.0f, titleW, 22.0f), 11.5f, cur ? ac : ink, cur ? 1 : 0, 0, 1);
                std::wstring sub2 = pending ? Tr(L"加载中…", L"Loading…")
                                            : (s.biliList[idx].owner.empty() ? L"BILIBILI" : s.biliList[idx].owner);
                TextIn(g, sub2, RectF(titleX, ry + 21.0f, titleW, 17.0f), 9.2f, pending ? ac : sub, 0, 0, 1);
                if (cur && (s.musicPlaying || pending)) {
                    SolidBrush d(ac);
                    g.FillEllipse(&d, 961.0f, ry + 17.5f, 7.0f, 7.0f);
                }
            }
            if (maxSc > 0) {
                FillRound(g, 978.0f, kMusicListY, 8.0f, kMusicListTrackH, 4.0f, Color(255, 232, 235, 248));
                FillRound(g, 978.0f, ExMusicThumbY(s), 8.0f, ExMusicThumbH(s), 4.0f, Color(210, 100, 104, 226));
            }
        }
    } else if (s.musicList.empty()) {
        TextIn(g, Tr(L"还没有歌曲\n点击右上角添加音乐", L"No tracks yet\nClick Add Music at top-right"),
               RectF(798.0f, 250.0f, 184.0f, 100.0f), 13.0f, sub, 0, 1, 1);
    } else {
        const int start = ExMusicScrollTop(s);
        const int total = (int)s.musicList.size();
        const int maxSc = ExMusicListMaxScroll(s);
        // 序号列按总曲目位数自适应宽度：超过 99 首时三位数序号（100+）也能完整显示，不被裁成两位
        const int numDigits = (int)std::to_wstring(total).size();
        const float numW = max(24.0f, (float)numDigits * 8.0f + 4.0f);
        const float titleX = 798.0f + numW + 2.0f;
        const float titleW = 954.0f - titleX;
        for (int r = 0; r < kMusicListRows; ++r) {
            const int idx = start + r;
            if (idx >= total) break;
            const float ry = kMusicListY + r * 48.0f;
            const bool cur = (idx == s.musicIdx && s.biliIdx < 0);
            if (cur) FillRound(g, 790.0f, ry, 184.0f, 42.0f, 10.0f, Color(255, 234, 236, 253));
            TextIn(g, std::to_wstring(idx + 1), RectF(798.0f, ry, numW, 42.0f), 11.0f, cur ? ac : sub, 1, 0, 1);
            TextIn(g, ExMusicStem(s.musicList[idx]), RectF(titleX, ry, titleW, 42.0f), 12.0f, cur ? ac : ink, cur ? 1 : 0, 0, 1);
            if (cur && s.musicPlaying) {
                SolidBrush d(ac);
                g.FillEllipse(&d, 961.0f, ry + 17.5f, 7.0f, 7.0f);
            }
        }
        // 右侧滚动条：总计超过 9 首时显示，可滚轮或拖动查看全部歌曲
        if (maxSc > 0) {
            FillRound(g, 978.0f, kMusicListY, 8.0f, kMusicListTrackH, 4.0f, Color(255, 232, 235, 248));
            FillRound(g, 978.0f, ExMusicThumbY(s), 8.0f, ExMusicThumbH(s), 4.0f, Color(210, 100, 104, 226));
        }
    }
}

