// lunar.h —— 农历 / 干支 / 24 节气 / 节日 小工具（只读数据表 + 纯计算）
// 农历月长表由 .NET ChineseLunisolarCalendar 生成（2020–2045 农历年），覆盖常用年份。
#pragma once
#include <string>
#include <cwchar>

namespace lunar {

struct YearRow {
    int year;        // 农历年（干支年）
    int nyM, nyD;    // 该农历年正月初一对应的公历月/日（公历年 = year）
    int leap;        // 闰月月份（1..12），-1 表示无闰月
    unsigned char lens[13];  // 按时间顺序各月天数（含闰月），0 表示无
};

inline const YearRow* Table(int& n) {
    static const YearRow kRows[] = {
        { 2020, 1, 25, 4,  {29,30,30,30,29,30,29,29,30,29,30,29,30} },
        { 2021, 2, 12, -1, {29,30,30,29,30,29,30,29,30,29,30,29} },
        { 2022, 2, 1, -1,  {30,29,30,29,30,30,29,30,29,30,29,30} },
        { 2023, 1, 22, 2,  {29,30,29,29,30,30,29,30,30,29,30,29,30} },
        { 2024, 2, 10, -1, {29,30,29,29,30,29,30,30,29,30,30,29} },
        { 2025, 1, 29, 6,  {30,29,30,29,29,30,29,30,29,30,30,30,29} },
        { 2026, 2, 17, -1, {30,29,30,29,29,30,29,29,30,30,30,29} },
        { 2027, 2, 6, -1,  {30,30,29,30,29,29,30,29,29,30,30,29} },
        { 2028, 1, 26, 5,  {30,30,30,29,30,29,29,30,29,29,30,30,29} },
        { 2029, 2, 13, -1, {30,30,29,30,29,30,29,30,29,29,30,30} },
        { 2030, 2, 3, -1,  {29,30,29,30,30,29,30,29,30,29,30,29} },
        { 2031, 1, 23, 3,  {29,30,30,29,30,29,30,30,29,30,29,30,29} },
        { 2032, 2, 11, -1, {30,29,29,30,29,30,30,29,30,30,29,30} },
        { 2033, 1, 31, 11, {29,30,29,29,30,29,30,29,30,30,30,29,30} },
        { 2034, 2, 19, -1, {29,30,29,29,30,29,30,29,30,30,29,30} },
        { 2035, 2, 8, -1,  {30,29,30,29,29,30,29,29,30,30,29,30} },
        { 2036, 1, 28, 6,  {30,30,29,30,29,29,30,29,29,30,29,30,30} },
        { 2037, 2, 15, -1, {30,30,29,30,29,29,30,29,29,30,29,30} },
        { 2038, 2, 4, -1,  {30,30,29,30,29,30,29,30,29,29,30,29} },
        { 2039, 1, 24, 5,  {30,30,29,30,30,29,30,29,30,29,30,29,29} },
        { 2040, 2, 12, -1, {30,29,30,30,29,30,29,30,30,29,30,29} },
        { 2041, 2, 1, -1,  {29,30,29,30,29,30,30,29,30,30,29,30} },
        { 2042, 1, 22, 2,  {29,30,29,29,30,29,30,29,30,30,29,30,30} },
        { 2043, 2, 10, -1, {29,30,29,29,30,29,29,30,30,29,30,30} },
        { 2044, 1, 30, 7,  {30,29,30,29,29,30,29,29,30,29,30,30,30} },
        { 2045, 2, 17, -1, {30,29,30,29,29,30,29,29,30,29,30,30} },
    };
    n = (int)(sizeof(kRows) / sizeof(kRows[0]));
    return kRows;
}

// 公历日 → 自 1970-01-01 起的天数（Howard Hinnant 算法，纯整数）
inline long long DaysFromCivil(int y, int m, int d) {
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153u * (unsigned)(m + (m > 2 ? -3 : 9)) + 2u) / 5u + (unsigned)d - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097LL + (long long)doe - 719468LL;
}

inline void CivilFromDays(long long z, int& y, int& m, int& d) {
    z += 719468LL;
    const long long era = (z >= 0 ? z : z - 146096LL) / 146097LL;
    const unsigned doe = (unsigned)(z - era * 146097LL);
    const unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    y = (int)yoe + (int)era * 400;
    const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    const unsigned mp = (5u * doy + 2u) / 153u;
    d = (int)(doy - (153u * mp + 2u) / 5u) + 1;
    m = (int)(mp + (mp < 10u ? 3u : (unsigned)-9));
    y += m <= 2;
}

inline int WeekdayMon(int y, int m, int d) {
    // 1970-01-01 是周四；返回 0=周一 .. 6=周日
    const long long z = DaysFromCivil(y, m, d);
    const int w = (int)((z + 3) % 7);   // 1970-01-01: (0+3)%7=3 → 周四
    return (w + 7) % 7;
}

inline int DaysInMonth(int y, int m) {
    static const int dm[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (m < 1 || m > 12) return 30;
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return dm[m - 1];
}

struct Date {
    bool valid = false;
    int year = 0;      // 农历年（干支纪年）
    int month = 1;     // 1..12（闰月时与正常月同号）
    int day = 1;
    bool leap = false;
    int monthDays = 30;
};

// 公历 → 农历
inline Date FromSolar(int gy, int gm, int gd) {
    Date out;
    int n = 0;
    const YearRow* rows = Table(n);
    const long long target = DaysFromCivil(gy, gm, gd);
    int pick = -1;
    for (int i = 0; i < n; ++i) {
        const long long ny = DaysFromCivil(rows[i].year, rows[i].nyM, rows[i].nyD);
        if (ny <= target) pick = i; else break;
    }
    if (pick < 0) return out;
    const YearRow& r = rows[pick];
    long long off = target - DaysFromCivil(r.year, r.nyM, r.nyD);
    const int total = (r.leap > 0) ? 13 : 12;
    for (int c = 0; c < total; ++c) {
        const int len = r.lens[c];
        if (off < len) {
            out.valid = true;
            out.year = r.year;
            out.day = (int)off + 1;
            out.monthDays = len;
            if (r.leap > 0 && c == r.leap) { out.month = r.leap; out.leap = true; }
            else if (r.leap > 0 && c > r.leap) { out.month = c; out.leap = false; }
            else { out.month = c + 1; out.leap = false; }
            return out;
        }
        off -= len;
    }
    return out;
}

inline const wchar_t* MonthName(int m) {
    static const wchar_t* kM[12] = {L"正月", L"二月", L"三月", L"四月", L"五月", L"六月",
                                    L"七月", L"八月", L"九月", L"十月", L"冬月", L"腊月"};
    return (m >= 1 && m <= 12) ? kM[m - 1] : L"";
}

inline std::wstring DayName(int d) {
    static const wchar_t* kN[10] = {L"初一", L"初二", L"初三", L"初四", L"初五", L"初六", L"初七", L"初八", L"初九", L"初十"};
    static const wchar_t* kX[10] = {L"十一", L"十二", L"十三", L"十四", L"十五", L"十六", L"十七", L"十八", L"十九", L"二十"};
    static const wchar_t* kY[10] = {L"廿一", L"廿二", L"廿三", L"廿四", L"廿五", L"廿六", L"廿七", L"廿八", L"廿九", L"三十"};
    if (d < 1 || d > 30) return L"";
    if (d <= 10) return kN[d - 1];
    if (d <= 20) return kX[d - 11];
    return kY[d - 21];
}

inline std::wstring GanZhi(int ly) {
    static const wchar_t* kStem[10] = {L"甲", L"乙", L"丙", L"丁", L"戊", L"己", L"庚", L"辛", L"壬", L"癸"};
    static const wchar_t* kBranch[12] = {L"子", L"丑", L"寅", L"卯", L"辰", L"巳", L"午", L"未", L"申", L"酉", L"戌", L"亥"};
    const int a = ((ly - 4) % 10 + 10) % 10;
    const int b = ((ly - 4) % 12 + 12) % 12;
    return std::wstring(kStem[a]) + kBranch[b];
}

// 「冬月十九」：初一显示为「冬月初一」，其余只显示日名
inline std::wstring MonthDay(int m, int d, bool withMonthAlways = false) {
    if (d == 1 || withMonthAlways) return std::wstring(MonthName(m)) + DayName(d);
    return DayName(d);
}

// 「丙午年冬月十九」
inline std::wstring Full(const Date& dt) {
    if (!dt.valid) return L"";
    return GanZhi(dt.year) + L"年" + MonthName(dt.month) + DayName(dt.day);
}

// 24 节气（21 世纪寿星公式：通式 [Y*D+C]-L，极少数年份 ±1 天）
inline const wchar_t* SolarTerm(int gy, int gm, int gd) {
    static const wchar_t* kNames[24] = {
        L"小寒", L"大寒", L"立春", L"雨水", L"惊蛰", L"春分", L"清明", L"谷雨", L"立夏", L"小满", L"芒种", L"夏至",
        L"小暑", L"大暑", L"立秋", L"处暑", L"白露", L"秋分", L"寒露", L"霜降", L"立冬", L"小雪", L"大雪", L"冬至"};
    static const double kC[24] = {
        5.4055, 20.12, 3.87, 18.73, 5.63, 20.646, 4.81, 20.1, 5.52, 21.04, 5.678, 21.37,
        7.108, 22.83, 7.5, 23.13, 7.646, 23.042, 8.318, 23.438, 7.438, 22.36, 7.18, 21.94};
    const int Y = gy % 100;
    for (int i = 0; i < 24; ++i) {
        if (i / 2 + 1 != gm) continue;
        int day = (int)(Y * 0.2422 + kC[i]) - (Y - 1) / 4;
        // 已知个别年份修正
        if (gy == 2026 && i == 23) day = 22;
        if (day == gd) return kNames[i];
    }
    return nullptr;
}

// 节日（公历固定 + 农历固定 + 除夕）；没有返回空
inline std::wstring Festival(int gy, int gm, int gd, const Date& ld) {
    if (gm == 1 && gd == 1) return L"元旦节";
    if (gm == 2 && gd == 14) return L"情人节";
    if (gm == 3 && gd == 8) return L"妇女节";
    if (gm == 3 && gd == 12) return L"植树节";
    if (gm == 4 && gd == 1) return L"愚人节";
    if (gm == 5 && gd == 1) return L"劳动节";
    if (gm == 5 && gd == 4) return L"青年节";
    if (gm == 6 && gd == 1) return L"儿童节";
    if (gm == 7 && gd == 1) return L"建党节";
    if (gm == 8 && gd == 1) return L"建军节";
    if (gm == 9 && gd == 10) return L"教师节";
    if (gm == 10 && gd == 1) return L"国庆节";
    if (gm == 10 && gd == 31) return L"万圣夜";
    if (gm == 12 && gd == 13) return L"国家公祭日";
    if (gm == 12 && gd == 24) return L"平安夜";
    if (gm == 12 && gd == 25) return L"圣诞节";
    if (ld.valid && !ld.leap) {
        if (ld.month == 1 && ld.day == 1) return L"春节";
        if (ld.month == 1 && ld.day == 15) return L"元宵节";
        if (ld.month == 2 && ld.day == 2) return L"龙抬头";
        if (ld.month == 5 && ld.day == 5) return L"端午节";
        if (ld.month == 7 && ld.day == 7) return L"七夕节";
        if (ld.month == 7 && ld.day == 15) return L"中元节";
        if (ld.month == 8 && ld.day == 15) return L"中秋节";
        if (ld.month == 9 && ld.day == 9) return L"重阳节";
        if (ld.month == 12 && ld.day == 8) return L"腊八节";
        if (ld.month == 12 && ld.day == 23) return L"小年";
        // 除夕：腊月最后一天
        if (ld.month == 12 && ld.day == ld.monthDays) return L"除夕";
    }
    return L"";
}

// 法定节假日（用于日历上的红色「休」角标；按现行放假惯例近似）
inline bool IsHoliday(int gy, int gm, int gd, const Date& ld) {
    // 元旦
    if (gm == 1 && gd >= 1 && gd <= 3) return true;
    // 春节：除夕 ~ 正月初六
    if (ld.valid && !ld.leap && ld.month == 1 && ld.day <= 6) return true;
    if (ld.valid && !ld.leap && ld.month == 12 && ld.day == ld.monthDays) return true;
    // 清明
    if (gm == 4) {
        const wchar_t* t = SolarTerm(gy, gm, gd);
        if (t && !wcscmp(t, L"清明")) return true;
    }
    // 劳动节
    if (gm == 5 && gd >= 1 && gd <= 5) return true;
    // 端午
    if (ld.valid && !ld.leap && ld.month == 5 && ld.day == 5) return true;
    // 中秋
    if (ld.valid && !ld.leap && ld.month == 8 && ld.day == 15) return true;
    // 国庆
    if (gm == 10 && gd >= 1 && gd <= 7) return true;
    return false;
}

} // namespace lunar