/* SPDX-License-Identifier: GPL-3.0-only */
/* Sprawdza kod wspólny programów pk-*: daty, święta, wydarzenia, sortowanie,
 * JSON i znaczniki muzyki. Użycie: test-tui [liczba uszkodzonych plików] [ziarno] */
#define main kalendarz_main
#include "../tui/pk-kalendarz.c"
#undef main
#include "../tui/tags.c"

static int bad, checks;

#define OK(c) (checks++, (c) ? (void)0 : (void)(bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #c)))

static bool same(const char *a, const char *b)
{
    if (!strcmp(a, b)) return true;
    printf("  jest „%s”, a powinno być „%s”\n", a, b);
    return false;
}

static void dates(void)
{
    static const struct { int y, m, d; } easters[] = { { 1961, 4, 2 }, { 2000, 4, 23 }, { 2008, 3, 23 }, { 2024, 3, 31 },
        { 2025, 4, 20 }, { 2026, 4, 5 }, { 2027, 3, 28 }, { 2038, 4, 25 } };
    static const struct { int y, m, d, w; } weeks[] = { { 2020, 12, 31, 53 }, { 2021, 1, 3, 53 }, { 2021, 1, 4, 1 },
        { 2024, 12, 30, 1 }, { 2026, 12, 28, 53 }, { 2027, 1, 4, 1 }, { 2023, 1, 1, 52 } };
    long z = to_days(date(1583, 1, 1));
    bool off;
    Date a;

    for (int y = 1583; y < 2500; y++)
        for (int m = 1; m <= 12; m++)
            for (int d = 1; d <= mdays(y, m); d++, z++) {
                a = from_days(z);
                if (to_days(date(y, m, d)) != z || a.y != y || a.m != m || a.d != d) { OK(!"dni"); return; }
            }
    OK(to_days(date(1970, 1, 1)) == 0 && weekday(date(1970, 1, 1)) == 3);
    OK(weekday(date(2026, 12, 27)) == 6 && weekday(date(1600, 2, 29)) == 1);
    for (int i = 0; i < LEN(easters); i++) OK(easter(easters[i].y) == to_days(date(easters[i].y, easters[i].m, easters[i].d)));
    for (int i = 0; i < LEN(weeks); i++) OK(iso_week(date(weeks[i].y, weeks[i].m, weeks[i].d)) == weeks[i].w);
    a = add_months(date(2026, 1, 31), 1);
    OK(a.y == 2026 && a.m == 2 && a.d == 28);
    a = add_months(date(2026, 1, 15), -13);
    OK(a.y == 2024 && a.m == 12 && a.d == 15);

    OK(same(holiday(date(2027, 3, 28), &off), "Wielkanoc, Początek czasu letniego") && off);
    OK(same(holiday(date(2016, 5, 26), &off), "Boże Ciało, Dzień Matki") && off);
    OK(same(holiday(date(2026, 10, 25), &off), "Koniec czasu letniego") && !off);
    OK(same(holiday(date(2024, 12, 24), &off), "Wigilia") && !off);
    OK(same(holiday(date(2025, 12, 24), &off), "Wigilia") && off);
    OK(!holiday(date(2026, 7, 7), &off) && !off);
    OK(!holiday(date(2010, 1, 6), &off));
}

static bool parsed(Event *e, const char *s)
{
    free(e->text);
    free(e->line);
    return parse_line(e, s);
}

static void events(void)
{
    Event e = { 0 };
    Date a;

    OK(parsed(&e, "2026-01-05 18:30 co tydzień Basen") && e.min == 18 * 60 + 30 && e.rep == 't' && same(e.text, "Basen"));
    OK(occurs(&e, date(2026, 1, 12)) && !occurs(&e, date(2026, 1, 13)) && !occurs(&e, date(2025, 12, 29)));
    OK(same(prefix(&e), "18:30 co tydzień "));
    OK(parsed(&e, "2026-01-31 co miesiąc Czynsz") && e.min == -1 && e.rep == 'm');
    OK(occurs(&e, date(2026, 2, 28)) && !occurs(&e, date(2026, 3, 30)) && occurs(&e, date(2026, 3, 31)));
    OK(parsed(&e, "2024-02-29 co rok Urodziny") && occurs(&e, date(2025, 2, 28)) && occurs(&e, date(2028, 2, 29)) && !occurs(&e, date(2028, 2, 28)));
    OK(parsed(&e, "2026-12-29 co rok 10:15 Kolejność dowolna") && e.min == 615 && e.rep == 'r' && same(e.text, "Kolejność dowolna"));
    OK(parsed(&e, "2026-12-29 25:00 to nie godzina") && e.min == -1 && same(e.text, "25:00 to nie godzina"));
    OK(!parsed(&e, "2026-02-30 nie ma takiego dnia") && same(e.line, "2026-02-30 nie ma takiego dnia"));
    OK(!parsed(&e, "# komentarz") && !parsed(&e, "") && !parsed(&e, "2026-12-291 x"));
    free(e.text);
    free(e.line);
    cur = date(2026, 5, 10);
    OK(parse_date("31.12", &a) && a.y == 2026 && a.m == 12 && a.d == 31);
    OK(parse_date("7", &a) && a.y == 2026 && a.m == 5 && a.d == 7);
    OK(parse_date(" 2027-01-02", &a) && a.y == 2027 && a.m == 1 && a.d == 2);
    OK(!parse_date("31.02", &a) && !parse_date("abc", &a) && !parse_date("", &a));
}

static void text(void)
{
    static const char *const sorted[] = { "a", "a2", "a10", "ą", "b", "Lody", "Łódź", "Mapa", "osa", "ósmy", "pan", "zebra", "źródło", "żaba" };
    static const char js[] = "{\"a\" : {\"id\":\"zły\",\"x\":[1,\"]}\"]} , \"id\":\"\\u017b\\u00f3\\u0142w \\\"\\ud83c\\udfb5\\\"\\n\",\"n\":-1.5e2,\"t\":true,\"z\":null}";
    char b[100], q[100];

    for (int i = 0; i < LEN(sorted); i++)
        for (int k = 0; k < LEN(sorted); k++) {
            int r = name_cmp(sorted[i], sorted[k]);
            if ((r > 0) - (r < 0) != (i > k) - (i < k)) { printf("  %s %s\n", sorted[i], sorted[k]); OK(!"kolejność"); }
        }
    OK(text_match("Zażółć gęślą jaźń", "jazn ZAZOLC") && text_match("abc", "") && !text_match("abc", "abd"));

    OK(json_str(json_get(js, "id"), b, sizeof b) && same(b, "Żółw \"\xf0\x9f\x8e\xb5\"\n"));
    OK(json_num(json_get(js, "n"), 0) == -150 && json_num(json_get(js, "t"), 0) == 1 && json_num(json_get(js, "z"), 7) == 7);
    OK(!json_get(js, "x") && !json_get("[1]", "x") && !json_get("{\"x\"", "x") && !json_get(NULL, "x"));
    OK(json_str("\"abcdef\"", b, 4) && same(b, "abc"));
    OK(json_str("\"\\ud83c\"", b, sizeof b) && same(b, "\xef\xbf\xbd"));
    OK(!json_str("\"\\u12", b, sizeof b) && !json_str("12", b, sizeof b));
    json_put(q, sizeof q, "a\"\\\nż");
    OK(same(q, "\"a\\\"\\\\\\u000aż\"") && json_str(q, b, sizeof b) && same(b, "a\"\\\nż"));

    fmt_time(3723.9, b, sizeof b); OK(same(b, "1:02:03"));
    fmt_time(-5, b, sizeof b); OK(same(b, "0:00"));
    fmt_size(113, b, sizeof b); OK(same(b, "113 B"));
    fmt_size(1234, b, sizeof b); OK(same(b, "1,2 KB"));
    fmt_size(999999, b, sizeof b); OK(same(b, "1,0 MB"));
    OK(has_ext("a/b.JPG", image_ext) && !has_ext("a.jpg/b", image_ext) && !has_ext("jpg", image_ext) && !has_ext("a.", image_ext));
}

/* -------------------------------------------- znaczniki plików muzycznych */

static uint8_t buf[4096];
static size_t len;

static void raw(const void *p, size_t n) { memcpy(buf + len, p, n); len += n; }
static void be(uint32_t v) { uint8_t b[4] = { v >> 24, v >> 16, v >> 8, v }; raw(b, 4); }
static void le(uint32_t v) { uint8_t b[4] = { v, v >> 8, v >> 16, v >> 24 }; raw(b, 4); }
static void frame(const char *id, const void *p, size_t n) { raw(id, 4); be(n); raw("\0\0", 2); raw(p, n); }
static void comment(const char *s) { le(strlen(s)); raw(s, strlen(s)); }
static size_t box(const char *id) { size_t at = len; be(0); raw(id, 4); return at; }
static void end(size_t at) { size_t n = len; len = at; be(n - at); len = n; }

static void comments(void)
{
    le(4); raw("test", 4);
    le(4);
    comment("ALBUM=Płyta"); comment("x=y"); comment("Title=Żółw"); comment("artist=Zespół");
}

static void build(int kind)
{
    static const char *const mp4_id[] = { "\251nam", "\251ART", "\251alb" }, *const value[] = { "Żółw", "Zespół", "Płyta" };
    size_t a, b, c, d;

    len = 0;
    switch (kind) {
    case 0:                            /* ID3v2.3: UTF-16, CP1250 podszywające się pod ISO-8859-1, UTF-8 */
        raw("ID3\3\0\0\0\0\1\110", 10);
        frame("TIT2", "\1\xff\xfe\x7b\1\xf3\0\x42\1w\0", 11);
        frame("TPE1", "\0Zesp\xf3\xb3", 7);
        frame("TALB", "\3P\xc5\x82yta", 7);
        break;
    case 1:                            /* ID3v2.2 i stary znacznik na końcu */
        raw("ID3\2\0\0\0\0\0\30", 10);
        raw("TT2\0\0\5\0\xafw\xb9\xb3", 11);
        len = 200;
        raw("TAGtytul", 8); len = 233; raw("Zesp\xf3\xb3", 6); len = 263; raw("P\xb3yta", 5); len = 328;
        break;
    case 2:                            /* FLAC */
        raw("fLaC\0\0\0\4info\204\0\2\0", 16);
        comments();
        break;
    case 3:                            /* Ogg Opus, komentarze podzielone między dwie strony */
        raw("OggS\0\2", 6); len = 26; raw("\1\10OpusHead", 10);
        raw("OggS\0\0", 6); a = len; len += 20; raw("\1\24OpusTags\4\0\0\0test\4\0\0\0", 22);
        (void)a;
        raw("OggS\0\1", 6); len += 20; b = len; raw("\1\0", 2);
        comment("ALBUM=Płyta"); comment("x=y"); comment("Title=Żółw"); comment("artist=Zespół");
        buf[b + 1] = len - b - 2;
        break;
    default:                           /* MP4 */
        a = box("ftyp"); raw("M4A ", 4); end(a);
        a = box("moov"); b = box("udta"); c = box("meta"); be(0); d = box("ilst");
        for (int i = 0; i < 3; i++) {
            size_t x = box(mp4_id[i]), y = box("data");
            be(1); be(0); raw(value[i], strlen(value[i])); end(y); end(x);
        }
        end(d); end(c); end(b); end(a);
    }
}

static void music(int rounds)
{
    char path[] = "/tmp/piorko-test-XXXXXX.mp3";
    const char *name = getenv("PLIK_TESTU") ? getenv("PLIK_TESTU") : path;
    Tags t;
    FILE *f;

    if (name == path) { int fd = mkstemps(path, 4); if (fd < 0) { puts("brak pliku tymczasowego"); exit(1); } close(fd); }
    for (int r = -5; r < rounds; r++) {
        memset(buf, 0, sizeof buf);
        build((r + 5) % 5);
        if (r >= 0) for (int k = rand() % 6 + 1; k--; ) {
            size_t at = rand() % 3 ? rand() % MIN(len, 80) : rand() % len;
            buf[at] = rand() % 3 ? (uint8_t)rand() : rand() % 2 ? 0 : 255;
        }
        if (r >= 0 && rand() % 4 == 0) len = rand() % len;
        if (!(f = fopen(name, "wb")) || fwrite(buf, 1, len, f) != len || fclose(f)) { puts("błąd zapisu"); exit(1); }
        read_tags(name, &t);
        if (r >= 0) continue;
        OK(same(t.title, r == -4 ? "Żwął" : "Żółw") && same(t.artist, "Zespół") && same(t.album, "Płyta"));
    }
    remove(name);
}

int main(int argc, char **argv)
{
    ui_init("test-tui");
    srand(argc > 2 ? atoi(argv[2]) : 1);
    dates();
    events();
    text();
    music(argc > 1 ? atoi(argv[1]) : 3000);
    printf("%d sprawdzeń, błędów: %d\n", checks, bad);
    return bad != 0;
}