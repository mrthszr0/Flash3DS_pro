#include <3ds.h>
#include <citro2d.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TOP_W         400.0f
#define TOP_H         240.0f
#define BOT_W         320.0f
#define BOT_H         240.0f

#define MAX_CARDS     256
#define MAX_TEXT_LEN  256
#define MAX_WRAP_LEN  384
#define Q_CAP         (MAX_CARDS + 1)
#define MAX_DECKS     16
#define PI_F          3.14159265f

typedef enum {
    STATE_MENU = 0,
    STATE_DECKS,
    STATE_SETTINGS,
    STATE_STUDY,
    STATE_SUMMARY
} AppState;

typedef struct {
    char question[MAX_TEXT_LEN];
    char answer[MAX_TEXT_LEN];
    bool seenWrong;
} Flashcard;

typedef struct {
    char name[64];
    char path[160];
    bool isBuiltIn;
    int count;
} DeckInfo;

typedef struct {
    float x, y, w, h;
} Rect;

/* ---- Global App Data ---- */
static Flashcard cards[MAX_CARDS];
static int cardCount = 0;

static int qData[Q_CAP];
static int qHead = 0;
static int qTail = 0;

static DeckInfo decks[MAX_DECKS];
static int deckCount = 0;
static int activeDeckIdx = 0;
static int deckCursor = 0;
static int deckScroll = 0;

static AppState appState = STATE_MENU;
static int menuCursor = 0;
static int settingsCursor = 0;

/* User Preferences */
static bool optPaperTheme = true;   /* true = Warm Index Card Paper, false = Dark Slate */
static bool optShuffle    = false;  /* Shuffle cards on start */
static bool optReverse    = false;  /* Show answer first, recall question */

/* Session Stats */
static bool showAnswer = false;
static int knownCount = 0;
static int repeatCount = 0;
static int currentStreak = 0;
static int bestStreak = 0;
static int lastAccuracy = -1;
static int lastBestStreak = 0;

/* Smooth Animation States */
static u32 frameTick = 0;
static float flipProgress = 0.0f;     /* 0.0 -> 1.0 during flip */
static bool  isFlipping   = false;
static bool  flipTarget   = false;    /* target showAnswer after midpoint */

static float tossProgress = 0.0f;     /* 0.0 -> 1.0 when swiping card away */
static bool  isTossing    = false;
static int   tossDir      = 0;        /* +1 = Bildim (Right), -1 = Tekrar (Left) */

static float cardEnter    = 1.0f;     /* 0.0 -> 1.0 spring-in for new card */
static float dispProgress = 0.0f;     /* smoothly interpolated progress bar */
static float cardDragX    = 0.0f;     /* live horizontal drag preview */
static bool  dragTracking = false;
static bool  dragMoved    = false;
static u16   dragStartX   = 0;
static u16   dragStartY   = 0;
static u16   lastTouchX   = 0;
static u16   lastTouchY   = 0;
static int   pressedBtnId = -1;

/* Simple LCG RNG seeded by system tick */
static u32 rngState = 0x12345678u;
static u32 nextRand(void) {
    rngState = rngState * 1664525u + 1013904223u;
    return rngState;
}

static bool hitRect(Rect r, u16 px, u16 py) {
    return (px >= r.x && px <= (r.x + r.w) && py >= r.y && py <= (r.y + r.h));
}

static float clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static float easeOutCubic(float t) {
    float u = 1.0f - clampf(t, 0.0f, 1.0f);
    return 1.0f - u * u * u;
}

static float easeInOutCubic(float t) {
    t = clampf(t, 0.0f, 1.0f);
    return (t < 0.5f) ? (4.0f * t * t * t) : (1.0f - powf(-2.0f * t + 2.0f, 3.0f) * 0.5f);
}

/* ---- Queue Helpers ---- */
static void queueReset(bool doShuffle) {
    qHead = 0;
    qTail = 0;
    int order[MAX_CARDS];
    for (int i = 0; i < cardCount; i++) {
        order[i] = i;
        cards[i].seenWrong = false;
    }
    if (doShuffle && cardCount > 1) {
        for (int i = cardCount - 1; i > 0; i--) {
            int j = (int)(nextRand() % (u32)(i + 1));
            int tmp = order[i];
            order[i] = order[j];
            order[j] = tmp;
        }
    }
    for (int i = 0; i < cardCount; i++) {
        qData[qTail] = order[i];
        qTail = (qTail + 1) % Q_CAP;
    }
}

static bool queueIsEmpty(void) { return qHead == qTail; }
static int  queueFront(void)   { return qData[qHead]; }
static int  queueSize(void)    { return (qTail - qHead + Q_CAP) % Q_CAP; }

static int queuePop(void) {
    int val = qData[qHead];
    qHead = (qHead + 1) % Q_CAP;
    return val;
}

static void queuePush(int val) {
    int nextTail = (qTail + 1) % Q_CAP;
    if (nextTail != qHead) {
        qData[qTail] = val;
        qTail = nextTail;
    }
}

/* ---- String & CSV Helpers ---- */
static void trimNewline(char* s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' || s[len - 1] == ' ')) {
        s[--len] = '\0';
    }
}

static void sanitizeTurkishFor3DS(const char* src, char* dst, size_t maxLen) {
    size_t j = 0;
    const unsigned char* p = (const unsigned char*)src;
    if (p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) p += 3;

    while (*p && j + 1 < maxLen) {
        if (p[0] == 0xC4 && p[1] == 0x9E) { dst[j++] = 'G'; p += 2; }
        else if (p[0] == 0xC4 && p[1] == 0x9F) { dst[j++] = 'g'; p += 2; }
        else if (p[0] == 0xC4 && p[1] == 0xB0) { dst[j++] = 'I'; p += 2; }
        else if (p[0] == 0xC4 && p[1] == 0xB1) { dst[j++] = 'i'; p += 2; }
        else if (p[0] == 0xC5 && p[1] == 0x9E) { dst[j++] = 'S'; p += 2; }
        else if (p[0] == 0xC5 && p[1] == 0x9F) { dst[j++] = 's'; p += 2; }
        else if (p[0] == 0xC3 && p[1] == 0x87) { dst[j++] = 'C'; p += 2; }
        else if (p[0] == 0xC3 && p[1] == 0xA7) { dst[j++] = 'c'; p += 2; }
        else if (p[0] == 0xC3 && p[1] == 0x96) { dst[j++] = 'O'; p += 2; }
        else if (p[0] == 0xC3 && p[1] == 0xB6) { dst[j++] = 'o'; p += 2; }
        else if (p[0] == 0xC3 && p[1] == 0x9C) { dst[j++] = 'U'; p += 2; }
        else if (p[0] == 0xC3 && p[1] == 0xBC) { dst[j++] = 'u'; p += 2; }
        else if (p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0x93 || p[2] == 0x94)) { dst[j++] = '-'; p += 3; }
        else if (p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0x98 || p[2] == 0x99)) { dst[j++] = '\''; p += 3; }
        else if (p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0x9C || p[2] == 0x9D)) { dst[j++] = '"'; p += 3; }
        else {
            dst[j++] = (char)(*p++);
        }
    }
    dst[j] = '\0';
}

static int wrapText(const char* src, char* dst, size_t maxLen, int maxCols) {
    size_t di = 0;
    int col = 0;
    int lines = 1;
    size_t i = 0;
    size_t len = strlen(src);

    while (i < len && di + 1 < maxLen) {
        if (src[i] == '\n') {
            dst[di++] = '\n';
            col = 0;
            lines++;
            i++;
            continue;
        }
        size_t wStart = i;
        while (i < len && src[i] != ' ' && src[i] != '\n') i++;
        int wLen = (int)(i - wStart);

        if (col > 0 && col + 1 + wLen > maxCols) {
            if (di + 1 < maxLen) dst[di++] = '\n';
            col = 0;
            lines++;
        } else if (col > 0) {
            if (di + 1 < maxLen) dst[di++] = ' ';
            col++;
        }

        for (int k = 0; k < wLen && di + 1 < maxLen; k++) {
            dst[di++] = src[wStart + k];
            col++;
            if (col >= maxCols && k + 1 < wLen && di + 1 < maxLen) {
                dst[di++] = '\n';
                col = 0;
                lines++;
            }
        }
        while (i < len && src[i] == ' ') i++;
    }
    dst[di] = '\0';
    return lines;
}

/* ---- Built-in Deck & SD Card Deck Scanner ---- */
static void loadBuiltInCards(void) {
    static const char* const defs[][2] = {
        {"45 yas AUK hastasinda ilk yaklasim, hiperplazi siniflamasi ve medikal tedavi?", "Once beta-hCG ile gebelik dislanir, sonra endometrial biyopsi yapilir. Hiperplazi atipisiz / atipili (EIN) ayrilir, medikal tedavide progestin (MPA veya LNG-RIA) kullanilir."},
        {"Gebelikte FDA ilac risk siniflamasi ve hormonal kontraseptiflerin grubu?", "Ilaclar guvenliden teratojene A, B, C, D ve X olarak siniflanir. Hormonal kontraseptifler gebelikte kullanim endikasyonu olmadigi icin X grubundadir."},
        {"PKOS Rotterdam tani kriterleri nelerdir ve hangi bulgu kriter degildir?", "3 kriterden 2'si gerekir: 1) Oligo/anovulasyon, 2) Klinik veya biyokimyasal hiperandrojenizm, 3) USG'de PCO gorunumu. Insulin direnci Rotterdam kriteri degildir."},
        {"PKOS'un uzun donem jinekolojik ve ureme komplikasyonlari nelerdir?", "Kronik anovulasyona bagli infertilite ve karsilanmamis ostrojen etkisiyle endometrium kanseri gelisir (ek olarak Tip 2 DM, dislipidemi ve metabolik sendrom)."},
        {"Ovulasyon dogrulamasinda serum progesteron ne zaman bakilir?", "Midluteal fazda, beklenen adetten yaklasik 7 gun once (28 gunluk siklusta 21. gun) bakilir. 3 ng/mL uzeri duzey ovulasyonu dogrular."},
        {"Ureme caginda duzensiz adet veya karin agrisi + kanamada ilk test?", "Serum veya idrar beta-hCG (gebelik testi) istenir. Aksi kanitlanana kadar gebelik ve ektopik gebelik mutlaka dislanmalidir."},
        {"11. hf gebede TA 160/110 mmHg ve 37. hf gebede siddetli bas agrisi on tanilari?", "20. haftadan once saptanan HT kronik hipertansiyondur. 37. haftada siddetli bas agrisinda ilk olarak agir bulgulu preeklampsi dusunulup acil TA ve tetkik bakilir."},
        {"Preeklampsi tanimi, 24 saatlik idrar proteini ve 34. haftada dogum sekli?", "20. hf sonrasi HT (>=140/90) + proteinuri (>=300 mg/24 sa) veya uc organ hasaridir. Agir preeklampside >=34. hf dogum planlanir, engel yoksa vajinal dogum secilir."},
        {"HELLP sendromu tani kriterleri nelerdir?", "Hemoliz (LDH >=600 U/L, sistosit), karaciger enzim yuksekligi (AST/ALT >=2x normal) ve trombositopeni (<100.000/mm3). Epigastrik / sag ust kadran agrisi tipiktir."},
        {"33. hf trafik kazasi sonrasi kanamasiz karin agrisi olan gebede kritik tani?", "Concealed (gizli) plasenta ablasyosu: kan retroplasental alanda birikebildiginden vajinal kanama olmadan da siddetli agri, sert uterus ve fetal distres gelisebilir."},
        {"Agrisiz parlak kirmizi vajinal kanamada ilk tani ve kontrendike islem?", "Plasenta previa dusunulur. Masif kanama tetikleyebileceginden plasenta yerlesimi USG ile gorulmeden dijital vajinal muayene (tuse) kesinlikle yapilmaz."},
        {"Preterm eylem tanimi ve 24-28. haftalar arasi temel tedavi uclusu?", "37. haftadan once duzenli kontraksiyon + servikal degisikliktir. 24-28 hf: antenatal kortikosteroid, steroid icin 48 saat tokoliz ve noroproteksiyon icin MgSO4."},
        {"30. haftada su gelmesi (PPROM / EMR) tani testleri ve yonetimi?", "Steril spekulumda gollenme, Nitrazin (mavi) ve Fern (egrelti otu) ile tani konur, tuseden kacinilir. Enfeksiyon yoksa steroid + antibiyotikle izlenir, 34. hf dogum."},
        {"Koryoamniyonit klinik bulgulari ve temel tedavi yaklasimi?", "Ates, maternal/fetal tasikardi, uterin hassasiyet ve kotu kokulu akinti gorulur. Tokoliz yapilmaz: IV Ampisilin + Gentamisin baslanip vajinal dogum induklenir."},
        {"IUGG (Fetal Buyume Geriligi) tanimi, en sik nedeni ve komplikasyonlari?", "Tahmini fetal agirlik veya karin cevresinin <10. persentil olmasidir. En sik neden plasental yetmezliktir. Hipoksi, olu dogum, hipoglisemi ve hipotermi riski artar."},
        {"Rh(-) gebede 8. hf kanamasinda ve sensitizasyon yoksa 28. hf yaklasim?", "Indirekt Coombs (IDC) bakilir, negatifse 8. hf kanamada Anti-D yapilir. 28. haftada IDC tekrarlanip rutin 300 mcg Anti-D uygulanir (bebek Rh+ ise dogumda 72 sa icinde)."},
        {"Reaktif NST kriterleri ve erken, gec, degisken deselerasyon nedenleri?", "Reaktif NST: 20 dk'da >=2 akselerasyon (>=32 hf: >=15 atim/dk, >=15 sn). Erken: bas basisi, Gec: uteroplasental yetmezlik, Degisken (variable): umblikal kord basisi."},
        {"Dogumun 3 evresi ve 7 kardinal hareketi (sirasiyla)?", "Evreler: 1) Dilatasyon, 2) Fetal dogum, 3) Plasenta ayrilmasi. Kardinal: Angajman, Inis, Fleksiyon, Ic rotasyon, Ekstansiyon, Dis rotasyon (restitusyon), Ekspulsiyon."},
        {"Omuz distosisi tanimi, ilk basamak manevralar ve kontrendike hamle?", "Bas dogduktan sonra on omzun simfizis pubise takilmasidir (kaplumbaga isareti). Ilk adim McRoberts manevrasi + suprapubik basidir, fundal basi kesin kontrendikedir."},
        {"Zor dogumda en sik maternal travma ve perine yirtigi dereceleri (OASIS)?", "En sik yaralanma perineal/cilt-mukoza laserasyonlaridir. 1: deri/mukoza, 2: kaslar, 3 (3a/3b/3c): anal sfinkter, 4: sfinkter + rektal mukoza. 3 ve 4. derece OASIS'tir."},
        {"Astim ve hipertansiyonu olan hastada oksitosine direncli atonide ilac?", "Misoprostol (PGE1). Cunku metilergometrin hipertansiyonda, karboprost (PGF2a) ise astimda bronkospazm nedeniyle kontrendikedir."},
        {"Komplet mol ile parsiyel mol ayrimi ve bosaltma sonrasi en onemli takip?", "Komplet mol 46,XX/XY (paternal), fetus yok, kar yagisi USG ve cok yuksek beta-hCG. Parsiyel mol triploiddir (69) ve fetal doku icerebilir. Takip seri beta-hCG iledir."},
        {"Postmenopozal kanamanin en sik nedeni ve endometrium 10 mm ise yaklasim?", "En sik neden atrofik endometriumdur ancak malignite mutlaka dislanmalidir. MHT almayan hastada endometrium >4 mm ise (or. 10 mm) endometrial biyopsi/histeroskopi yapilir."},
        {"Over kistinde benign-malign ayrimi ve 24. hf gebede halsizlik + guatrda ilk test?", "Over kistinde TVUSG (solid alan, papiller yapi, kalin septa, asit, Doppler), menopoz durumu ve CA-125/HE4 bakilir. Halsizlik + guatrli gebede ilk tetkik serum TSH'tir."},
        {"Cogul gebelik koryonisite, CRL onemi ve sifiliz/PID temel noktalari?", "Lambda isareti dikoryonik, T isareti monokoryoniktir, gebelik yasinda en dogru olcum CRL'dir. Sifiliz sankri agrisizdir. PID ayaktan tedavi Seftriakson+Doksisiklin+Metronidazol."},
    };
    int total = (int)(sizeof(defs) / sizeof(defs[0]));
    if (total > MAX_CARDS) total = MAX_CARDS;
    cardCount = total;
    for (int i = 0; i < cardCount; i++) {
        sanitizeTurkishFor3DS(defs[i][0], cards[i].question, MAX_TEXT_LEN);
        sanitizeTurkishFor3DS(defs[i][1], cards[i].answer, MAX_TEXT_LEN);
        cards[i].seenWrong = false;
    }
}

static int countCardsInCSV(const char* path) {
    FILE* f = fopen(path, "r");
    if (!f) return 0;
    char line[MAX_TEXT_LEN * 2 + 16];
    int cnt = 0;
    while (fgets(line, sizeof(line), f) && cnt < MAX_CARDS) {
        trimNewline(line);
        if (line[0] == '\0' || line[0] == '#') continue;
        char* sep = strchr(line, ';');
        if (sep && sep != line && sep[1] != '\0') cnt++;
    }
    fclose(f);
    return cnt;
}

static bool loadCardsFromCSV(const char* path) {
    FILE* f = fopen(path, "r");
    if (!f) return false;
    char line[MAX_TEXT_LEN * 2 + 16];
    cardCount = 0;
    while (fgets(line, sizeof(line), f) && cardCount < MAX_CARDS) {
        trimNewline(line);
        char cleanLine[MAX_TEXT_LEN * 2 + 16];
        sanitizeTurkishFor3DS(line, cleanLine, sizeof(cleanLine));
        if (cleanLine[0] == '\0' || cleanLine[0] == '#') continue;
        char* sep = strchr(cleanLine, ';');
        if (!sep) continue;
        *sep = '\0';
        const char* q = cleanLine;
        const char* a = sep + 1;
        while (*a == ' ') a++;
        if (q[0] == '\0' || a[0] == '\0') continue;
        snprintf(cards[cardCount].question, MAX_TEXT_LEN, "%.*s", MAX_TEXT_LEN - 1, q);
        snprintf(cards[cardCount].answer, MAX_TEXT_LEN, "%.*s", MAX_TEXT_LEN - 1, a);
        cards[cardCount].seenWrong = false;
        cardCount++;
    }
    fclose(f);
    return cardCount > 0;
}

static bool endsWithCsv(const char* name) {
    size_t len = strlen(name);
    if (len < 5) return false;
    const char* ext = name + len - 4;
    return (ext[0] == '.' &&
            (ext[1] == 'c' || ext[1] == 'C') &&
            (ext[2] == 's' || ext[2] == 'S') &&
            (ext[3] == 'v' || ext[3] == 'V'));
}

static void scanCsvDirectory(const char* dirPath) {
    DIR* dir = opendir(dirPath);
    if (!dir) return;
    struct dirent* ent;
    while ((ent = readdir(dir)) != NULL && deckCount < MAX_DECKS) {
        if (ent->d_name[0] == '.') continue;
        if (!endsWithCsv(ent->d_name)) continue;

        char fullPath[160];
        if (dirPath[strlen(dirPath) - 1] == '/') {
            snprintf(fullPath, sizeof(fullPath), "%.*s%.*s", 60, dirPath, 96, ent->d_name);
        } else {
            snprintf(fullPath, sizeof(fullPath), "%.*s/%.*s", 60, dirPath, 95, ent->d_name);
        }

        int cnt = countCardsInCSV(fullPath);
        if (cnt <= 0) continue;

        /* Avoid duplicate path */
        bool dup = false;
        for (int i = 0; i < deckCount; i++) {
            if (strcmp(decks[i].path, fullPath) == 0) { dup = true; break; }
        }
        if (dup) continue;

        /* Build nice display name without .csv */
        char cleanName[64];
        snprintf(cleanName, sizeof(cleanName), "%.*s", (int)sizeof(cleanName) - 1, ent->d_name);
        size_t nl = strlen(cleanName);
        if (nl > 4) cleanName[nl - 4] = '\0';
        for (size_t k = 0; cleanName[k]; k++) {
            if (cleanName[k] == '_' || cleanName[k] == '-') cleanName[k] = ' ';
        }
        if (cleanName[0] >= 'a' && cleanName[0] <= 'z') cleanName[0] -= 32;

        sanitizeTurkishFor3DS(cleanName, decks[deckCount].name, sizeof(decks[deckCount].name));
        snprintf(decks[deckCount].path, sizeof(decks[deckCount].path), "%s", fullPath);
        decks[deckCount].isBuiltIn = false;
        decks[deckCount].count = cnt;
        deckCount++;
    }
    closedir(dir);
}

static void scanAllDecks(void) {
    deckCount = 0;
    /* Deck 0: Always available Built-in Kadin Dogum Sozlu Deck */
    snprintf(decks[0].name, sizeof(decks[0].name), "Kadin Dogum Sozlu");
    snprintf(decks[0].path, sizeof(decks[0].path), "Dahili Deste (25 Kart)");
    decks[0].isBuiltIn = true;
    decks[0].count = 25;
    deckCount = 1;

    scanCsvDirectory("sdmc:/Flash3DS");
    scanCsvDirectory("sdmc:/3ds");
    scanCsvDirectory("sdmc:/");
}

static void activateDeck(int idx) {
    if (idx < 0 || idx >= deckCount) idx = 0;
    activeDeckIdx = idx;
    if (decks[idx].isBuiltIn) {
        loadBuiltInCards();
    } else {
        if (!loadCardsFromCSV(decks[idx].path)) {
            activeDeckIdx = 0;
            loadBuiltInCards();
        }
    }
}

static void startStudySession(bool forceShuffle) {
    activateDeck(activeDeckIdx);
    queueReset(forceShuffle || optShuffle);
    showAnswer = false;
    knownCount = 0;
    repeatCount = 0;
    currentStreak = 0;
    bestStreak = 0;
    isFlipping = false;
    flipProgress = 0.0f;
    isTossing = false;
    tossProgress = 0.0f;
    cardEnter = 0.0f;
    dispProgress = 0.0f;
    cardDragX = 0.0f;
    dragTracking = false;
    appState = STATE_STUDY;
}

/* ---- Custom Tactile 2D UI Primitives ---- */
static void drawRoundedRect(float x, float y, float w, float h, float r, u32 color) {
    if (w <= 0.5f || h <= 0.5f) return;
    if (r > w * 0.5f) r = w * 0.5f;
    if (r > h * 0.5f) r = h * 0.5f;
    if (r < 1.0f) {
        C2D_DrawRectSolid(x, y, 0.5f, w, h, color);
        return;
    }
    C2D_DrawRectSolid(x + r, y, 0.5f, w - 2.0f * r, h, color);
    C2D_DrawRectSolid(x, y + r, 0.5f, w, h - 2.0f * r, color);
    C2D_DrawCircleSolid(x + r,     y + r,     0.5f, r, color);
    C2D_DrawCircleSolid(x + w - r, y + r,     0.5f, r, color);
    C2D_DrawCircleSolid(x + r,     y + h - r, 0.5f, r, color);
    C2D_DrawCircleSolid(x + w - r, y + h - r, 0.5f, r, color);
}

/* Rounded top corners only (for card header bands) */
static void drawTopRoundedRect(float x, float y, float w, float h, float r, u32 color) {
    if (w <= 0.5f || h <= 0.5f) return;
    if (r > w * 0.5f) r = w * 0.5f;
    if (r > h) r = h;
    if (r < 1.0f) {
        C2D_DrawRectSolid(x, y, 0.5f, w, h, color);
        return;
    }
    C2D_DrawRectSolid(x + r, y, 0.5f, w - 2.0f * r, h, color);
    C2D_DrawRectSolid(x, y + r, 0.5f, w, h - r, color);
    C2D_DrawCircleSolid(x + r,     y + r, 0.5f, r, color);
    C2D_DrawCircleSolid(x + w - r, y + r, 0.5f, r, color);
}

static void drawRoundedBorder(float x, float y, float w, float h, float r, float thickness, u32 borderClr, u32 fillClr) {
    drawRoundedRect(x, y, w, h, r, borderClr);
    float innerR = (r > thickness) ? (r - thickness) : 0.0f;
    drawRoundedRect(x + thickness, y + thickness, w - 2.0f * thickness, h - 2.0f * thickness, innerR, fillClr);
}

static void drawTextScaled(C2D_TextBuf buf, const char* str, float x, float y, float sx, float sy, u32 color, u32 flags) {
    if (sx < 0.05f || sy < 0.05f || !str || str[0] == '\0') return;
    C2D_Text t;
    C2D_TextParse(&t, buf, str);
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor | flags, x, y, 0.5f, sx, sy, color);
}

static float measureTextHeight(C2D_TextBuf buf, const char* str, float scale) {
    C2D_Text t;
    C2D_TextParse(&t, buf, str);
    C2D_TextOptimize(&t);
    float w = 0.0f, h = 0.0f;
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    return h;
}

static void drawTactileButton(
    C2D_TextBuf buf, Rect r, float radius,
    u32 faceClr, u32 lipClr, u32 borderClr,
    const char* title, const char* subtitle, u32 textClr,
    bool selected, bool pressed
) {
    float pressOffset = pressed ? 3.0f : 0.0f;
    /* Outer selection glow */
    if (selected) {
        drawRoundedRect(r.x - 3.0f, r.y - 3.0f + pressOffset, r.w + 6.0f, r.h + 8.0f - pressOffset, radius + 3.0f, borderClr);
    }
    /* 3D bottom bevel/lip */
    drawRoundedRect(r.x, r.y + 4.0f, r.w, r.h, radius, lipClr);
    /* Main face */
    drawRoundedRect(r.x, r.y + pressOffset, r.w, r.h, radius, faceClr);

    float cx = r.x + r.w * 0.5f;
    if (subtitle && subtitle[0] != '\0') {
        drawTextScaled(buf, title, cx, r.y + pressOffset + r.h * 0.22f, 0.58f, 0.58f, textClr, C2D_AlignCenter);
        drawTextScaled(buf, subtitle, cx, r.y + pressOffset + r.h * 0.58f, 0.42f, 0.42f, C2D_Color32(0xE2, 0xE8, 0xF0, 0xD0), C2D_AlignCenter);
    } else {
        float th = measureTextHeight(buf, title, 0.56f);
        drawTextScaled(buf, title, cx, r.y + pressOffset + (r.h - th) * 0.5f, 0.56f, 0.56f, textClr, C2D_AlignCenter);
    }
}

/* Draws the signature stacked-card icon (matching user's icon.png aesthetic) */
static void drawHeroLogoCards(float x, float y, float bobY) {
    /* Subtle shadow */
    drawRoundedRect(x + 8.0f, y + 18.0f, 68.0f, 56.0f, 9.0f, C2D_Color32(0x07, 0x0B, 0x10, 0xFF));
    /* Back royal-blue card */
    drawRoundedRect(x + 12.0f, y + bobY * 0.6f, 66.0f, 54.0f, 9.0f, C2D_Color32(0x2F, 0x81, 0xF7, 0xFF));
    /* Front cream card with emerald outline */
    drawRoundedBorder(
        x, y + 10.0f + bobY, 66.0f, 54.0f, 9.0f, 3.0f,
        C2D_Color32(0x23, 0x86, 0x36, 0xFF),
        C2D_Color32(0xFA, 0xF7, 0xF0, 0xFF)
    );
    /* Decorative text bars inside front card */
    drawRoundedRect(x + 12.0f, y + 26.0f + bobY, 40.0f, 6.0f, 3.0f, C2D_Color32(0x1E, 0x29, 0x3B, 0xFF));
    drawRoundedRect(x + 12.0f, y + 38.0f + bobY, 28.0f, 6.0f, 3.0f, C2D_Color32(0x23, 0x86, 0x36, 0xFF));
}

/* Draws a crisp physical flashcard with index-card lines, header strip, pill badge, and 3D flip scaling */
static void drawPhysicalCard(
    C2D_TextBuf buf,
    float cx, float cy,
    float baseW, float baseH,
    float scaleX, float scaleY,
    bool isBackSide,
    const char* badgeText,
    const char* indexTag,
    const char* bodyText,
    const char* footerHint,
    bool paperTheme,
    int swipeTint /* 0=none, +1=green, -1=amber */
) {
    float w = baseW * scaleX;
    float h = baseH * scaleY;
    float x = cx - w * 0.5f;
    float y = cy - h * 0.5f;
    float r = 11.0f * scaleY;
    if (r > w * 0.45f) r = w * 0.45f;

    /* Dynamic desk shadow beneath card */
    u32 clrShadow = C2D_Color32(0x07, 0x0B, 0x11, 0xFF);
    drawRoundedRect(x + 3.0f, y + 7.0f, w, h, r, clrShadow);

    /* When edge-on during flip, show physical cardboard edge thickness */
    if (scaleX < 0.08f) {
        u32 edgeClr = paperTheme ? C2D_Color32(0xD6, 0xCF, 0xC2, 0xFF) : C2D_Color32(0x47, 0x55, 0x69, 0xFF);
        drawRoundedRect(cx - 2.5f, y, 5.0f, h, 2.0f, edgeClr);
        return;
    }

    /* Card surface & accent colors */
    u32 cardBg, headerBg, ruleClr, textClr, mutedClr, borderClr;
    if (paperTheme) {
        if (!isBackSide) {
            cardBg    = C2D_Color32(0xFA, 0xF7, 0xF0, 0xFF); /* Warm cream index card */
            headerBg  = C2D_Color32(0x25, 0x63, 0xEB, 0xFF); /* Royal blue band */
            ruleClr   = C2D_Color32(0xE3, 0xEC, 0xF6, 0xFF); /* Faint notebook blue lines */
            textClr   = C2D_Color32(0x18, 0x22, 0x32, 0xFF); /* Crisp dark ink */
            mutedClr  = C2D_Color32(0x64, 0x74, 0x8B, 0xFF);
            borderClr = C2D_Color32(0xD8, 0xD2, 0xC5, 0xFF);
        } else {
            cardBg    = C2D_Color32(0xF1, 0xFA, 0xF4, 0xFF); /* Soft mint paper */
            headerBg  = C2D_Color32(0x16, 0xA3, 0x4A, 0xFF); /* Vibrant emerald band */
            ruleClr   = C2D_Color32(0xD5, 0xEC, 0xDD, 0xFF); /* Soft mint lines */
            textClr   = C2D_Color32(0x12, 0x29, 0x1D, 0xFF);
            mutedClr  = C2D_Color32(0x4B, 0x74, 0x5E, 0xFF);
            borderClr = C2D_Color32(0xB8, 0xDE, 0xC7, 0xFF);
        }
    } else {
        if (!isBackSide) {
            cardBg    = C2D_Color32(0x1B, 0x23, 0x32, 0xFF);
            headerBg  = C2D_Color32(0x25, 0x63, 0xEB, 0xFF);
            ruleClr   = C2D_Color32(0x26, 0x31, 0x44, 0xFF);
            textClr   = C2D_Color32(0xF1, 0xF5, 0xF9, 0xFF);
            mutedClr  = C2D_Color32(0x94, 0xA3, 0xB8, 0xFF);
            borderClr = C2D_Color32(0x33, 0x41, 0x55, 0xFF);
        } else {
            cardBg    = C2D_Color32(0x14, 0x26, 0x20, 0xFF);
            headerBg  = C2D_Color32(0x16, 0xA3, 0x4A, 0xFF);
            ruleClr   = C2D_Color32(0x1E, 0x36, 0x2E, 0xFF);
            textClr   = C2D_Color32(0xEC, 0xFD, 0xF5, 0xFF);
            mutedClr  = C2D_Color32(0x86, 0xEF, 0xAC, 0xFF);
            borderClr = C2D_Color32(0x22, 0x54, 0x3D, 0xFF);
        }
    }

    /* Override border highlight during swipe drag/toss */
    if (swipeTint > 0) borderClr = C2D_Color32(0x22, 0xC5, 0x5E, 0xFF);
    if (swipeTint < 0) borderClr = C2D_Color32(0xF5, 0x9E, 0x0B, 0xFF);

    /* Card outer rim + paper body */
    float rim = (swipeTint != 0) ? 2.5f : 1.5f;
    drawRoundedBorder(x, y, w, h, r, rim, borderClr, cardBg);

    /* Colored top header strip */
    float hdrH = 26.0f * scaleY;
    drawTopRoundedRect(x + rim, y + rim, w - 2.0f * rim, hdrH, (r > rim) ? (r - rim) : 0.0f, headerBg);

    /* Classic thin coral/red index-card rule right beneath header on paper theme */
    if (paperTheme) {
        u32 redRule = isBackSide ? C2D_Color32(0x86, 0xEF, 0xAC, 0xFF) : C2D_Color32(0xF2, 0xB8, 0xB5, 0xFF);
        C2D_DrawRectSolid(x + rim + 4.0f * scaleX, y + rim + hdrH + 4.0f * scaleY, 0.5f, w - 2.0f * rim - 8.0f * scaleX, 1.5f, redRule);
    }

    /* Subtle horizontal ruled index-card lines */
    float ruleStart = y + rim + hdrH + 28.0f * scaleY;
    float ruleStep  = 22.0f * scaleY;
    for (int ln = 0; ln < 5; ln++) {
        float ry = ruleStart + (float)ln * ruleStep;
        if (ry < y + h - 22.0f * scaleY) {
            C2D_DrawRectSolid(x + 14.0f * scaleX, ry, 0.5f, w - 28.0f * scaleX, 1.0f, ruleClr);
        }
    }

    /* Only draw text once card is turned far enough to be legible */
    if (scaleX >= 0.16f) {
        u32 white = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
        /* Header left badge & right card index */
        drawTextScaled(buf, badgeText, x + 14.0f * scaleX, y + rim + 5.0f * scaleY, 0.48f * scaleX, 0.48f * scaleY, white, 0);
        drawTextScaled(buf, indexTag, x + w - 14.0f * scaleX, y + rim + 5.0f * scaleY, 0.46f * scaleX, 0.46f * scaleY, C2D_Color32(0xE2, 0xE8, 0xF0, 0xFF), C2D_AlignRight);

        /* Main body text — dynamically choose crisp font scale & vertically center */
        int textLen = (int)strlen(bodyText);
        float textScale = (!isBackSide && textLen < 95) ? 0.58f : ((textLen < 145) ? 0.52f : 0.48f);
        int maxCols     = (textScale >= 0.57f) ? 35 : ((textScale >= 0.51f) ? 40 : 44);

        char wrapped[MAX_WRAP_LEN];
        int numLines = wrapText(bodyText, wrapped, sizeof(wrapped), maxCols);
        float estH = (float)numLines * (24.0f * textScale) * scaleY;
        float contentTop = y + rim + hdrH + 8.0f * scaleY;
        float contentBot = y + h - 22.0f * scaleY;
        float textY = contentTop + ((contentBot - contentTop) - estH) * 0.46f;
        if (textY < contentTop + 4.0f * scaleY) textY = contentTop + 4.0f * scaleY;

        drawTextScaled(buf, wrapped, cx, textY, textScale * scaleX, textScale * scaleY, textClr, C2D_AlignCenter);

        /* Subtle footer prompt inside card */
        if (footerHint && footerHint[0] != '\0') {
            drawTextScaled(buf, footerHint, cx, y + h - 18.0f * scaleY, 0.39f * scaleX, 0.39f * scaleY, mutedClr, C2D_AlignCenter);
        }
    }

    /* Floating swipe stamp badge when dragging or tossing */
    if (swipeTint != 0 && scaleX > 0.5f) {
        u32 stampClr = (swipeTint > 0) ? C2D_Color32(0x16, 0xA3, 0x4A, 0xFF) : C2D_Color32(0xD9, 0x77, 0x06, 0xFF);
        const char* stampLbl = (swipeTint > 0) ? "BILDIM" : "TEKRAR";
        float sx = (swipeTint > 0) ? (x + 14.0f) : (x + w - 96.0f);
        drawRoundedRect(sx, y + 36.0f, 82.0f, 24.0f, 6.0f, stampClr);
        drawTextScaled(buf, stampLbl, sx + 41.0f, y + 40.0f, 0.50f, 0.50f, C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF), C2D_AlignCenter);
    }
}

/* ---- Action Triggers ---- */
static void triggerFlip(void) {
    if (isTossing || isFlipping || queueIsEmpty()) return;
    isFlipping = true;
    flipProgress = 0.0f;
    flipTarget = !showAnswer;
}

static void triggerToss(int dir) {
    if (isTossing || isFlipping || queueIsEmpty()) return;
    isTossing = true;
    tossProgress = 0.0f;
    tossDir = dir;
}

static void finishToss(void) {
    if (queueIsEmpty()) return;
    int idx = queuePop();
    if (tossDir > 0) {
        knownCount++;
        currentStreak++;
        if (currentStreak > bestStreak) bestStreak = currentStreak;
    } else {
        cards[idx].seenWrong = true;
        queuePush(idx);
        repeatCount++;
        currentStreak = 0;
    }
    showAnswer = false;
    isTossing = false;
    tossProgress = 0.0f;
    tossDir = 0;
    cardDragX = 0.0f;
    cardEnter = 0.0f;

    if (queueIsEmpty()) {
        int totalAttempts = cardCount + repeatCount;
        lastAccuracy = (totalAttempts > 0) ? (int)((cardCount * 100) / totalAttempts) : 100;
        if (bestStreak > lastBestStreak) lastBestStreak = bestStreak;
        appState = STATE_SUMMARY;
    }
}

/* ---- Screen Renderers ---- */
static void renderMenuTop(C2D_TextBuf buf) {
    u32 clrBg      = C2D_Color32(0x0D, 0x13, 0x1D, 0xFF);
    u32 clrPanel   = C2D_Color32(0x16, 0x1F, 0x2E, 0xFF);
    u32 clrBorder  = C2D_Color32(0x28, 0x35, 0x4A, 0xFF);
    u32 clrBlue    = C2D_Color32(0x2F, 0x81, 0xF7, 0xFF);
    u32 clrGreen   = C2D_Color32(0x22, 0xC5, 0x5E, 0xFF);
    u32 clrAmber   = C2D_Color32(0xF5, 0x9E, 0x0B, 0xFF);
    u32 clrWhite   = C2D_Color32(0xF8, 0xFA, 0xFC, 0xFF);
    u32 clrMuted   = C2D_Color32(0x94, 0xA3, 0xB8, 0xFF);

    C2D_DrawRectSolid(0, 0, 0.5f, TOP_W, TOP_H, clrBg);
    /* Top & bottom signature accent bars matching user's banner.png */
    C2D_DrawRectSolid(0, 0, 0.5f, TOP_W, 5.0f, clrBlue);
    C2D_DrawRectSolid(0, TOP_H - 4.0f, 0.5f, TOP_W, 4.0f, clrGreen);

    float bob = sinf((float)frameTick * 0.045f) * 3.0f;
    drawHeroLogoCards(34.0f, 24.0f, bob);

    /* Title & Subtitle */
    drawTextScaled(buf, "Flash3DS", 128.0f, 26.0f, 0.92f, 0.92f, clrWhite, 0);
    drawRoundedRect(256.0f, 34.0f, 46.0f, 18.0f, 9.0f, C2D_Color32(0x1E, 0x3A, 0x5F, 0xFF));
    drawTextScaled(buf, "v2.0", 279.0f, 36.0f, 0.42f, 0.42f, C2D_Color32(0x60, 0xA5, 0xFA, 0xFF), C2D_AlignCenter);
    drawTextScaled(buf, "Cift Ekranli Fiziksel Kart Deneyimi", 128.0f, 64.0f, 0.46f, 0.46f, clrMuted, 0);

    /* Active Deck Summary Card */
    drawRoundedBorder(22.0f, 108.0f, 356.0f, 110.0f, 12.0f, 1.5f, clrBorder, clrPanel);
    drawRoundedRect(34.0f, 120.0f, 4.0f, 34.0f, 2.0f, clrBlue);
    drawTextScaled(buf, "AKTIF DESTE", 46.0f, 119.0f, 0.38f, 0.38f, clrBlue, 0);
    drawTextScaled(buf, decks[activeDeckIdx].name, 46.0f, 134.0f, 0.58f, 0.58f, clrWhite, 0);

    /* Info Pills Row */
    char pill1[32];
    snprintf(pill1, sizeof(pill1), "%d Kart", decks[activeDeckIdx].count);
    drawRoundedRect(34.0f, 166.0f, 82.0f, 24.0f, 12.0f, C2D_Color32(0x1E, 0x29, 0x3B, 0xFF));
    drawTextScaled(buf, pill1, 75.0f, 171.0f, 0.44f, 0.44f, clrWhite, C2D_AlignCenter);

    const char* modeLbl = optShuffle ? "Karisik" : "Sirali";
    drawRoundedRect(124.0f, 166.0f, 86.0f, 24.0f, 12.0f, C2D_Color32(0x1E, 0x29, 0x3B, 0xFF));
    drawTextScaled(buf, modeLbl, 167.0f, 171.0f, 0.44f, 0.44f, clrGreen, C2D_AlignCenter);

    const char* themeLbl = optPaperTheme ? "Kagit Tema" : "Koyu Tema";
    drawRoundedRect(218.0f, 166.0f, 100.0f, 24.0f, 12.0f, C2D_Color32(0x1E, 0x29, 0x3B, 0xFF));
    drawTextScaled(buf, themeLbl, 268.0f, 171.0f, 0.44f, 0.44f, clrAmber, C2D_AlignCenter);

    if (lastAccuracy >= 0) {
        char rec[80];
        snprintf(rec, sizeof(rec), "Son Tur Basarisi: %%%d   -   En Iyi Seri: %d", lastAccuracy, lastBestStreak);
        drawTextScaled(buf, rec, 200.0f, 197.0f, 0.40f, 0.40f, clrMuted, C2D_AlignCenter);
    } else {
        drawTextScaled(buf, "Baslamak icin alt ekrandan Calismaya Basla'ya dokun", 200.0f, 197.0f, 0.40f, 0.40f, clrMuted, C2D_AlignCenter);
    }
}

static void renderMenuBottom(C2D_TextBuf buf) {
    u32 clrBg     = C2D_Color32(0x0D, 0x13, 0x1D, 0xFF);
    u32 clrWhite  = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
    u32 clrMuted  = C2D_Color32(0x64, 0x74, 0x8B, 0xFF);
    u32 clrGlow   = C2D_Color32(0x60, 0xA5, 0xFA, 0xFF);

    C2D_DrawRectSolid(0, 0, 0.5f, BOT_W, BOT_H, clrBg);
    drawTextScaled(buf, "ANA MENU", BOT_W * 0.5f, 10.0f, 0.44f, 0.44f, clrMuted, C2D_AlignCenter);

    Rect rStart    = { 24.0f,  34.0f, 272.0f, 56.0f };
    Rect rDecks    = { 24.0f, 104.0f, 272.0f, 44.0f };
    Rect rSettings = { 24.0f, 160.0f, 272.0f, 44.0f };

    char startSub[48];
    snprintf(startSub, sizeof(startSub), "%d kart hazir  (A)", decks[activeDeckIdx].count);
    drawTactileButton(
        buf, rStart, 11.0f,
        C2D_Color32(0x25, 0x63, 0xEB, 0xFF),
        C2D_Color32(0x1D, 0x4E, 0xD8, 0xFF),
        clrGlow,
        "Calismaya Basla", startSub, clrWhite,
        menuCursor == 0, pressedBtnId == 0
    );
    /* Crisp Play Triangle Icon inside Start Button */
    float py = rStart.y + (pressedBtnId == 0 ? 3.0f : 0.0f);
    C2D_DrawTriangle(
        46.0f, py + 19.0f, clrWhite,
        46.0f, py + 37.0f, clrWhite,
        61.0f, py + 28.0f, clrWhite,
        0.5f
    );

    char deckSub[32];
    snprintf(deckSub, sizeof(deckSub), "%d deste bulundu", deckCount);
    drawTactileButton(
        buf, rDecks, 10.0f,
        C2D_Color32(0x1B, 0x26, 0x38, 0xFF),
        C2D_Color32(0x11, 0x18, 0x27, 0xFF),
        C2D_Color32(0x22, 0xC5, 0x5E, 0xFF),
        "Desteler ve CSV", deckSub, clrWhite,
        menuCursor == 1, pressedBtnId == 1
    );
    drawRoundedRect(34.0f, rDecks.y + 10.0f + (pressedBtnId == 1 ? 3.0f : 0.0f), 5.0f, 24.0f, 2.5f, C2D_Color32(0x22, 0xC5, 0x5E, 0xFF));

    char setSub[48];
    snprintf(setSub, sizeof(setSub), "%s - %s", optPaperTheme ? "Kagit" : "Koyu", optShuffle ? "Karisik" : "Sirali");
    drawTactileButton(
        buf, rSettings, 10.0f,
        C2D_Color32(0x1B, 0x26, 0x38, 0xFF),
        C2D_Color32(0x11, 0x18, 0x27, 0xFF),
        C2D_Color32(0xF5, 0x9E, 0x0B, 0xFF),
        "Ayarlar ve Gorunum", setSub, clrWhite,
        menuCursor == 2, pressedBtnId == 2
    );
    drawRoundedRect(34.0f, rSettings.y + 10.0f + (pressedBtnId == 2 ? 3.0f : 0.0f), 5.0f, 24.0f, 2.5f, C2D_Color32(0xF5, 0x9E, 0x0B, 0xFF));

    drawTextScaled(buf, "Dokun veya D-Pad/A   -   START: Cikis", BOT_W * 0.5f, 218.0f, 0.40f, 0.40f, clrMuted, C2D_AlignCenter);
}

static void renderDecksTop(C2D_TextBuf buf) {
    u32 clrBg     = C2D_Color32(0x0D, 0x13, 0x1D, 0xFF);
    u32 clrPanel  = C2D_Color32(0x16, 0x1F, 0x2E, 0xFF);
    u32 clrBorder = C2D_Color32(0x28, 0x35, 0x4A, 0xFF);
    u32 clrGreen  = C2D_Color32(0x22, 0xC5, 0x5E, 0xFF);
    u32 clrWhite  = C2D_Color32(0xF8, 0xFA, 0xFC, 0xFF);
    u32 clrMuted  = C2D_Color32(0x94, 0xA3, 0xB8, 0xFF);

    C2D_DrawRectSolid(0, 0, 0.5f, TOP_W, TOP_H, clrBg);
    C2D_DrawRectSolid(0, 0, 0.5f, TOP_W, 5.0f, clrGreen);

    drawTextScaled(buf, "DESTE SECIMI", 24.0f, 18.0f, 0.62f, 0.62f, clrWhite, 0);
    drawTextScaled(buf, "SD karttaki /Flash3DS/ veya /3ds/ CSV dosyalari otomatik taranir", 24.0f, 44.0f, 0.40f, 0.40f, clrMuted, 0);

    DeckInfo* d = &decks[deckCursor];
    drawRoundedBorder(24.0f, 70.0f, 352.0f, 146.0f, 12.0f, 1.5f, clrBorder, clrPanel);
    drawRoundedRect(38.0f, 84.0f, 88.0f, 22.0f, 11.0f, d->isBuiltIn ? C2D_Color32(0x1E, 0x3A, 0x5F, 0xFF) : C2D_Color32(0x14, 0x43, 0x2B, 0xFF));
    drawTextScaled(buf, d->isBuiltIn ? "DAHILI" : "SD KART", 82.0f, 88.0f, 0.40f, 0.40f, clrWhite, C2D_AlignCenter);

    drawTextScaled(buf, d->name, 38.0f, 114.0f, 0.64f, 0.64f, clrWhite, 0);
    char info[96];
    snprintf(info, sizeof(info), "Toplam %d kart  -  Konum: %.56s", d->count, d->path);
    drawTextScaled(buf, info, 38.0f, 144.0f, 0.42f, 0.42f, clrMuted, 0);

    drawTextScaled(buf, "Format ipucu: Her satir 'Soru;Cevap' seklinde olmali.", 38.0f, 182.0f, 0.41f, 0.41f, C2D_Color32(0x60, 0xA5, 0xFA, 0xFF), 0);
}

static void renderDecksBottom(C2D_TextBuf buf) {
    u32 clrBg    = C2D_Color32(0x0D, 0x13, 0x1D, 0xFF);
    u32 clrWhite = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
    u32 clrMuted = C2D_Color32(0x94, 0xA3, 0xB8, 0xFF);
    u32 clrGreen = C2D_Color32(0x22, 0xC5, 0x5E, 0xFF);

    C2D_DrawRectSolid(0, 0, 0.5f, BOT_W, BOT_H, clrBg);

    /* Top bar with Back button */
    Rect rBack = { 12.0f, 10.0f, 74.0f, 26.0f };
    drawRoundedRect(rBack.x, rBack.y, rBack.w, rBack.h, 8.0f, C2D_Color32(0x1E, 0x29, 0x3B, 0xFF));
    drawTextScaled(buf, "< Geri", rBack.x + 37.0f, rBack.y + 5.0f, 0.44f, 0.44f, clrWhite, C2D_AlignCenter);
    drawTextScaled(buf, "DESTELER", BOT_W * 0.5f + 16.0f, 14.0f, 0.48f, 0.48f, clrMuted, C2D_AlignCenter);

    int visible = 3;
    for (int row = 0; row < visible; row++) {
        int idx = deckScroll + row;
        if (idx >= deckCount) break;
        Rect r = { 18.0f, 48.0f + (float)row * 56.0f, 284.0f, 46.0f };
        bool sel = (idx == deckCursor);
        bool act = (idx == activeDeckIdx);
        char sub[48];
        snprintf(sub, sizeof(sub), "%d Kart%s", decks[idx].count, act ? "  -  Secili" : "");
        drawTactileButton(
            buf, r, 10.0f,
            act ? C2D_Color32(0x17, 0x3B, 0x2C, 0xFF) : C2D_Color32(0x1B, 0x26, 0x38, 0xFF),
            C2D_Color32(0x10, 0x16, 0x24, 0xFF),
            clrGreen,
            decks[idx].name, sub, clrWhite,
            sel, false
        );
    }

    drawTextScaled(buf, "A / Dokun: Sec   -   B: Ana Menu", BOT_W * 0.5f, 218.0f, 0.40f, 0.40f, clrMuted, C2D_AlignCenter);
}

static void renderSettingsTop(C2D_TextBuf buf) {
    u32 clrBg = C2D_Color32(0x0D, 0x13, 0x1D, 0xFF);
    C2D_DrawRectSolid(0, 0, 0.5f, TOP_W, TOP_H, clrBg);
    C2D_DrawRectSolid(0, 0, 0.5f, TOP_W, 5.0f, C2D_Color32(0xF5, 0x9E, 0x0B, 0xFF));

    drawTextScaled(buf, "CANLI KART ONIZLEME", TOP_W * 0.5f, 16.0f, 0.48f, 0.48f, C2D_Color32(0x94, 0xA3, 0xB8, 0xFF), C2D_AlignCenter);

    /* Live interactive preview of selected theme & direction */
    const char* sampleBadge = optReverse ? "CEVAP (TERS)" : "SORU";
    const char* sampleText  = optReverse
        ? "Agrisiz parlak kirmizi kanamada ilk tani: Plasenta Previa."
        : "Agrisiz parlak kirmizi vajinal kanamada ilk tani nedir?";
    drawPhysicalCard(
        buf, TOP_W * 0.5f, 134.0f, 336.0f, 160.0f, 1.0f, 1.0f,
        optReverse, sampleBadge, "#01 / 25", sampleText,
        optPaperTheme ? "Kagit Indeks Karti Temasi" : "Gece Koyu Kart Temasi",
        optPaperTheme, 0
    );
}

static void drawToggleRow(C2D_TextBuf buf, Rect r, const char* label, const char* valText, bool on, bool selected) {
    u32 face = C2D_Color32(0x1B, 0x26, 0x38, 0xFF);
    u32 lip  = C2D_Color32(0x10, 0x16, 0x24, 0xFF);
    if (selected) {
        drawRoundedRect(r.x - 3.0f, r.y - 3.0f, r.w + 6.0f, r.h + 8.0f, 12.0f, C2D_Color32(0xF5, 0x9E, 0x0B, 0xFF));
    }
    drawRoundedRect(r.x, r.y + 3.0f, r.w, r.h, 10.0f, lip);
    drawRoundedRect(r.x, r.y, r.w, r.h, 10.0f, face);

    drawTextScaled(buf, label, r.x + 14.0f, r.y + 13.0f, 0.50f, 0.50f, C2D_Color32(0xF8, 0xFA, 0xFC, 0xFF), 0);

    /* Pill Toggle Switch */
    float swX = r.x + r.w - 60.0f;
    float swY = r.y + 10.0f;
    u32 pillBg = on ? C2D_Color32(0x16, 0xA3, 0x4A, 0xFF) : C2D_Color32(0x33, 0x41, 0x55, 0xFF);
    drawRoundedRect(swX, swY, 46.0f, 24.0f, 12.0f, pillBg);
    float knobX = on ? (swX + 34.0f) : (swX + 12.0f);
    C2D_DrawCircleSolid(knobX, swY + 12.0f, 0.5f, 9.0f, C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF));

    drawTextScaled(buf, valText, swX - 8.0f, r.y + 14.0f, 0.42f, 0.42f, C2D_Color32(0x94, 0xA3, 0xB8, 0xFF), C2D_AlignRight);
}

static void renderSettingsBottom(C2D_TextBuf buf) {
    u32 clrBg    = C2D_Color32(0x0D, 0x13, 0x1D, 0xFF);
    u32 clrWhite = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
    u32 clrMuted = C2D_Color32(0x94, 0xA3, 0xB8, 0xFF);

    C2D_DrawRectSolid(0, 0, 0.5f, BOT_W, BOT_H, clrBg);

    Rect rBack = { 12.0f, 10.0f, 74.0f, 26.0f };
    drawRoundedRect(rBack.x, rBack.y, rBack.w, rBack.h, 8.0f, C2D_Color32(0x1E, 0x29, 0x3B, 0xFF));
    drawTextScaled(buf, "< Geri", rBack.x + 37.0f, rBack.y + 5.0f, 0.44f, 0.44f, clrWhite, C2D_AlignCenter);
    drawTextScaled(buf, "AYARLAR", BOT_W * 0.5f + 16.0f, 14.0f, 0.48f, 0.48f, clrMuted, C2D_AlignCenter);

    Rect r0 = { 18.0f,  48.0f, 284.0f, 44.0f };
    Rect r1 = { 18.0f, 102.0f, 284.0f, 44.0f };
    Rect r2 = { 18.0f, 156.0f, 284.0f, 44.0f };

    drawToggleRow(buf, r0, "Kart Temasi", optPaperTheme ? "Kagit" : "Koyu", optPaperTheme, settingsCursor == 0);
    drawToggleRow(buf, r1, "Karisik Sirala", optShuffle ? "Acik" : "Kapali", optShuffle, settingsCursor == 1);
    drawToggleRow(buf, r2, "Ters Mod", optReverse ? "Acik" : "Kapali", optReverse, settingsCursor == 2);

    drawTextScaled(buf, "Dokun veya A: Degistir   -   B: Ana Menu", BOT_W * 0.5f, 218.0f, 0.40f, 0.40f, clrMuted, C2D_AlignCenter);
}

static void renderStudyTop(C2D_TextBuf buf) {
    u32 clrDesk    = C2D_Color32(0x0E, 0x15, 0x20, 0xFF);
    u32 clrHud     = C2D_Color32(0x09, 0x0E, 0x16, 0xFF);
    u32 clrWhite   = C2D_Color32(0xF8, 0xFA, 0xFC, 0xFF);
    u32 clrGreen   = C2D_Color32(0x22, 0xC5, 0x5E, 0xFF);
    u32 clrGold    = C2D_Color32(0xF5, 0x9E, 0x0B, 0xFF);
    u32 clrMuted   = C2D_Color32(0x94, 0xA3, 0xB8, 0xFF);

    C2D_DrawRectSolid(0, 0, 0.5f, TOP_W, TOP_H, clrDesk);

    /* Sleek Top HUD Bar (28px) */
    C2D_DrawRectSolid(0, 0, 0.5f, TOP_W, 28.0f, clrHud);
    char leftHud[32];
    snprintf(leftHud, sizeof(leftHud), "%d / %d", knownCount, cardCount);
    drawTextScaled(buf, leftHud, 12.0f, 6.0f, 0.46f, 0.46f, clrWhite, 0);

    /* Smooth animated rounded progress bar */
    float targetP = (cardCount > 0) ? ((float)knownCount / (float)cardCount) : 0.0f;
    dispProgress += (targetP - dispProgress) * 0.16f;
    float barX = 76.0f, barY = 10.0f, barW = 216.0f, barH = 8.0f;
    drawRoundedRect(barX, barY, barW, barH, 4.0f, C2D_Color32(0x1E, 0x29, 0x3B, 0xFF));
    if (dispProgress > 0.01f) {
        float fillW = barW * clampf(dispProgress, 0.0f, 1.0f);
        if (fillW < 8.0f) fillW = 8.0f;
        drawRoundedRect(barX, barY, fillW, barH, 4.0f, clrGreen);
    }

    /* Streak pill on right */
    char streakTxt[32];
    snprintf(streakTxt, sizeof(streakTxt), "Seri %d", currentStreak);
    u32 streakBg  = (currentStreak >= 3) ? C2D_Color32(0x45, 0x2B, 0x08, 0xFF) : C2D_Color32(0x16, 0x20, 0x30, 0xFF);
    u32 streakClr = (currentStreak >= 3) ? clrGold : clrMuted;
    drawRoundedRect(310.0f, 5.0f, 78.0f, 18.0f, 9.0f, streakBg);
    drawTextScaled(buf, streakTxt, 349.0f, 7.0f, 0.41f, 0.41f, streakClr, C2D_AlignCenter);

    if (queueIsEmpty()) return;

    /* Physical Card Stack Underneath (shows real deck depth!) */
    int rem = queueSize();
    u32 stack1 = optPaperTheme ? C2D_Color32(0xD5, 0xCE, 0xC1, 0xFF) : C2D_Color32(0x15, 0x1C, 0x28, 0xFF);
    u32 stack2 = optPaperTheme ? C2D_Color32(0xB6, 0xAF, 0xA2, 0xFF) : C2D_Color32(0x11, 0x17, 0x22, 0xFF);
    float cardBaseW = 356.0f;
    float cardBaseH = 172.0f;
    float centerX   = TOP_W * 0.5f;
    float centerY   = 128.0f;

    if (rem >= 3) {
        drawRoundedRect(centerX - (cardBaseW - 28.0f) * 0.5f, centerY - cardBaseH * 0.5f + 13.0f, cardBaseW - 28.0f, cardBaseH, 10.0f, stack2);
    }
    if (rem >= 2) {
        drawRoundedRect(centerX - (cardBaseW - 14.0f) * 0.5f, centerY - cardBaseH * 0.5f + 7.0f, cardBaseW - 14.0f, cardBaseH, 10.0f, stack1);
    }

    /* Compute active card transform (enter spring + flip + drag + toss) */
    float ent = easeOutCubic(cardEnter);
    float cx = centerX + cardDragX;
    float cy = centerY + (1.0f - ent) * 14.0f;
    float sx = 0.94f + 0.06f * ent;
    float sy = 0.94f + 0.06f * ent;
    int swipeTint = 0;

    if (cardDragX > 24.0f) swipeTint = 1;
    else if (cardDragX < -24.0f) swipeTint = -1;

    if (isFlipping) {
        float ft = easeInOutCubic(flipProgress);
        float c = fabsf(cosf(ft * PI_F));
        sx *= c;
        sy *= (1.0f + 0.045f * sinf(ft * PI_F));
    }

    if (isTossing) {
        float tt = easeOutCubic(tossProgress);
        cx += (float)tossDir * (tt * 430.0f);
        cy += tt * 22.0f;
        sx *= (1.0f - 0.12f * tt);
        sy *= (1.0f - 0.12f * tt);
        swipeTint = tossDir;
    }

    int idx = queueFront();
    Flashcard* cur = &cards[idx];
    bool showingBackVisual = showAnswer;
    bool displayAnswerText = optReverse ? !showingBackVisual : showingBackVisual;

    const char* badge = !showingBackVisual
        ? (optReverse ? "CEVAP (ON YUZ)" : "SORU")
        : (optReverse ? "SORU (ARKA YUZ)" : "CEVAP");
    const char* body = displayAnswerText ? cur->answer : cur->question;
    const char* hint = !showingBackVisual
        ? "Cevabi gormek icin A'ya bas veya alt ekrana dokun"
        : "Saga kaydir / A: Bildim   -   Sola kaydir / B: Tekrar";

    char idxTag[32];
    snprintf(idxTag, sizeof(idxTag), "Kart #%02d", idx + 1);

    drawPhysicalCard(
        buf, cx, cy, cardBaseW, cardBaseH, sx, sy,
        showingBackVisual, badge, idxTag, body, hint,
        optPaperTheme, swipeTint
    );
}

static void renderStudyBottom(C2D_TextBuf buf) {
    u32 clrBg     = C2D_Color32(0x0D, 0x13, 0x1D, 0xFF);
    u32 clrWhite  = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
    u32 clrMuted  = C2D_Color32(0x94, 0xA3, 0xB8, 0xFF);

    C2D_DrawRectSolid(0, 0, 0.5f, BOT_W, BOT_H, clrBg);

    /* Compact Top Utility Bar */
    Rect rMenu    = { 10.0f, 8.0f, 70.0f, 26.0f };
    Rect rShuffle = { 238.0f, 8.0f, 72.0f, 26.0f };
    drawRoundedRect(rMenu.x, rMenu.y, rMenu.w, rMenu.h, 8.0f, C2D_Color32(0x1B, 0x26, 0x38, 0xFF));
    drawTextScaled(buf, "< Menu", rMenu.x + 35.0f, rMenu.y + 5.0f, 0.43f, 0.43f, clrWhite, C2D_AlignCenter);

    drawTextScaled(buf, decks[activeDeckIdx].name, BOT_W * 0.5f, 12.0f, 0.41f, 0.41f, clrMuted, C2D_AlignCenter);

    drawRoundedRect(rShuffle.x, rShuffle.y, rShuffle.w, rShuffle.h, 8.0f, C2D_Color32(0x1B, 0x26, 0x38, 0xFF));
    drawTextScaled(buf, "Karistir", rShuffle.x + 36.0f, rShuffle.y + 5.0f, 0.42f, 0.42f, C2D_Color32(0x60, 0xA5, 0xFA, 0xFF), C2D_AlignCenter);

    if (!showAnswer) {
        /* Front state: Big tactile physical Flip Pad */
        Rect rFlip = { 22.0f, 54.0f, 276.0f, 124.0f };
        float pressY = (pressedBtnId == 10) ? 3.0f : 0.0f;
        drawRoundedRect(rFlip.x, rFlip.y + 5.0f, rFlip.w, rFlip.h, 14.0f, C2D_Color32(0x1A, 0x3A, 0x7A, 0xFF));
        drawRoundedBorder(
            rFlip.x, rFlip.y + pressY, rFlip.w, rFlip.h, 14.0f, 2.0f,
            C2D_Color32(0x60, 0xA5, 0xFA, 0xFF),
            C2D_Color32(0x25, 0x63, 0xEB, 0xFF)
        );
        /* Decorative flip mini-cards icon inside pad */
        drawRoundedRect(138.0f, rFlip.y + pressY + 20.0f, 34.0f, 24.0f, 4.0f, C2D_Color32(0x93, 0xC5, 0xFD, 0xFF));
        drawRoundedRect(148.0f, rFlip.y + pressY + 26.0f, 34.0f, 24.0f, 4.0f, C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF));
        drawTextScaled(buf, "Karti Cevir", BOT_W * 0.5f, rFlip.y + pressY + 62.0f, 0.68f, 0.68f, clrWhite, C2D_AlignCenter);
        drawTextScaled(buf, "Dokun veya (A) tusuna bas", BOT_W * 0.5f, rFlip.y + pressY + 90.0f, 0.42f, 0.42f, C2D_Color32(0xDB, 0xEA, 0xFE, 0xFF), C2D_AlignCenter);

        char remTxt[48];
        snprintf(remTxt, sizeof(remTxt), "Kalan: %d kart   -   Tekrar: %d", queueSize(), repeatCount);
        drawTextScaled(buf, remTxt, BOT_W * 0.5f, 204.0f, 0.43f, 0.43f, clrMuted, C2D_AlignCenter);
    } else {
        /* Back state: Swipe hint + 2 big tactile decision buttons + Flip Back pill */
        drawTextScaled(buf, "<< Sola Kaydir: Tekrar    Saga Kaydir: Bildim >>", BOT_W * 0.5f, 46.0f, 0.38f, 0.38f, clrMuted, C2D_AlignCenter);

        Rect rRepeat = { 18.0f,  68.0f, 136.0f, 90.0f };
        Rect rKnown  = { 166.0f, 68.0f, 136.0f, 90.0f };
        Rect rBackQ  = { 86.0f, 174.0f, 148.0f, 32.0f };

        drawTactileButton(
            buf, rRepeat, 12.0f,
            C2D_Color32(0xD9, 0x77, 0x06, 0xFF),
            C2D_Color32(0x92, 0x40, 0x0E, 0xFF),
            C2D_Color32(0xFD, 0xBA, 0x74, 0xFF),
            "Tekrar Et", "(B / L)", clrWhite,
            false, pressedBtnId == 11
        );
        drawTactileButton(
            buf, rKnown, 12.0f,
            C2D_Color32(0x16, 0xA3, 0x4A, 0xFF),
            C2D_Color32(0x16, 0x65, 0x34, 0xFF),
            C2D_Color32(0x86, 0xEF, 0xAC, 0xFF),
            "Bildim", "(A / R)", clrWhite,
            false, pressedBtnId == 12
        );

        drawRoundedRect(rBackQ.x, rBackQ.y, rBackQ.w, rBackQ.h, 16.0f, C2D_Color32(0x1B, 0x26, 0x38, 0xFF));
        drawTextScaled(buf, "Soruya Don  (X)", rBackQ.x + rBackQ.w * 0.5f, rBackQ.y + 8.0f, 0.44f, 0.44f, C2D_Color32(0xCB, 0xD5, 0xE1, 0xFF), C2D_AlignCenter);
    }
}

static void renderSummaryTop(C2D_TextBuf buf) {
    u32 clrBg     = C2D_Color32(0x0D, 0x13, 0x1D, 0xFF);
    u32 clrPanel  = C2D_Color32(0x16, 0x1F, 0x2E, 0xFF);
    u32 clrBorder = C2D_Color32(0x22, 0xC5, 0x5E, 0xFF);
    u32 clrGreen  = C2D_Color32(0x22, 0xC5, 0x5E, 0xFF);
    u32 clrGold   = C2D_Color32(0xF5, 0x9E, 0x0B, 0xFF);
    u32 clrBlue   = C2D_Color32(0x3B, 0x82, 0xF6, 0xFF);
    u32 clrWhite  = C2D_Color32(0xF8, 0xFA, 0xFC, 0xFF);
    u32 clrMuted  = C2D_Color32(0x94, 0xA3, 0xB8, 0xFF);

    C2D_DrawRectSolid(0, 0, 0.5f, TOP_W, TOP_H, clrBg);
    C2D_DrawRectSolid(0, 0, 0.5f, TOP_W, 5.0f, clrGreen);

    drawRoundedBorder(22.0f, 22.0f, 356.0f, 196.0f, 14.0f, 2.0f, clrBorder, clrPanel);
    drawRoundedRect(138.0f, 34.0f, 124.0f, 22.0f, 11.0f, C2D_Color32(0x14, 0x43, 0x2B, 0xFF));
    drawTextScaled(buf, "TUR TAMAMLANDI", 200.0f, 38.0f, 0.42f, 0.42f, clrGreen, C2D_AlignCenter);

    drawTextScaled(buf, "Tebrikler! Harika Calisma.", 200.0f, 66.0f, 0.62f, 0.62f, clrWhite, C2D_AlignCenter);
    drawTextScaled(buf, decks[activeDeckIdx].name, 200.0f, 92.0f, 0.44f, 0.44f, clrMuted, C2D_AlignCenter);

    /* 3 Stat Tiles */
    float ty = 120.0f, tw = 100.0f, th = 74.0f;
    char s1[16], s2[16], s3[16];
    snprintf(s1, sizeof(s1), "%%%d", (lastAccuracy >= 0) ? lastAccuracy : 100);
    snprintf(s2, sizeof(s2), "%d", bestStreak);
    snprintf(s3, sizeof(s3), "%d", repeatCount);

    drawRoundedRect(38.0f,  ty, tw, th, 10.0f, C2D_Color32(0x1E, 0x29, 0x3B, 0xFF));
    drawTextScaled(buf, s1, 88.0f, ty + 14.0f, 0.72f, 0.72f, clrGreen, C2D_AlignCenter);
    drawTextScaled(buf, "Basari", 88.0f, ty + 48.0f, 0.42f, 0.42f, clrMuted, C2D_AlignCenter);

    drawRoundedRect(150.0f, ty, tw, th, 10.0f, C2D_Color32(0x1E, 0x29, 0x3B, 0xFF));
    drawTextScaled(buf, s2, 200.0f, ty + 14.0f, 0.72f, 0.72f, clrGold, C2D_AlignCenter);
    drawTextScaled(buf, "En Iyi Seri", 200.0f, ty + 48.0f, 0.42f, 0.42f, clrMuted, C2D_AlignCenter);

    drawRoundedRect(262.0f, ty, tw, th, 10.0f, C2D_Color32(0x1E, 0x29, 0x3B, 0xFF));
    drawTextScaled(buf, s3, 312.0f, ty + 14.0f, 0.72f, 0.72f, clrBlue, C2D_AlignCenter);
    drawTextScaled(buf, "Tekrar", 312.0f, ty + 48.0f, 0.42f, 0.42f, clrMuted, C2D_AlignCenter);
}

static void renderSummaryBottom(C2D_TextBuf buf) {
    u32 clrBg    = C2D_Color32(0x0D, 0x13, 0x1D, 0xFF);
    u32 clrWhite = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);

    C2D_DrawRectSolid(0, 0, 0.5f, BOT_W, BOT_H, clrBg);

    Rect rAgain   = { 24.0f,  28.0f, 272.0f, 54.0f };
    Rect rShuffle = { 24.0f,  96.0f, 272.0f, 48.0f };
    Rect rMenu    = { 24.0f, 158.0f, 272.0f, 48.0f };

    drawTactileButton(
        buf, rAgain, 11.0f,
        C2D_Color32(0x16, 0xA3, 0x4A, 0xFF),
        C2D_Color32(0x16, 0x65, 0x34, 0xFF),
        C2D_Color32(0x86, 0xEF, 0xAC, 0xFF),
        "Tekrar Calis (A)", NULL, clrWhite,
        true, pressedBtnId == 20
    );
    drawTactileButton(
        buf, rShuffle, 10.0f,
        C2D_Color32(0x25, 0x63, 0xEB, 0xFF),
        C2D_Color32(0x1D, 0x4E, 0xD8, 0xFF),
        C2D_Color32(0x93, 0xC5, 0xFD, 0xFF),
        "Karisik Tekrar (Y)", NULL, clrWhite,
        false, pressedBtnId == 21
    );
    drawTactileButton(
        buf, rMenu, 10.0f,
        C2D_Color32(0x1B, 0x26, 0x38, 0xFF),
        C2D_Color32(0x10, 0x16, 0x24, 0xFF),
        C2D_Color32(0x94, 0xA3, 0xB8, 0xFF),
        "Ana Menuye Don (B)", NULL, clrWhite,
        false, pressedBtnId == 22
    );
}

int main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;

    gfxInitDefault();
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) {
        gfxExit();
        return 0;
    }
    if (!C2D_Init(C2D_DEFAULT_MAX_OBJECTS)) {
        C3D_Fini();
        gfxExit();
        return 0;
    }
    C2D_Prepare();

    C3D_RenderTarget* top    = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    C3D_RenderTarget* bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    C2D_TextBuf dynBuf       = C2D_TextBufNew(8192);

    if (!top || !bottom || !dynBuf) {
        if (dynBuf) C2D_TextBufDelete(dynBuf);
        C2D_Fini();
        C3D_Fini();
        gfxExit();
        return 0;
    }

    rngState = (u32)(svcGetSystemTick() & 0xFFFFFFFFu) ^ 0xA5A55A5Au;
    scanAllDecks();
    activateDeck(0);

    while (aptMainLoop()) {
        frameTick++;
        hidScanInput();
        u32 kDown = hidKeysDown();
        u32 kHeld = hidKeysHeld();
        u32 kUp   = hidKeysUp();

        touchPosition touch;
        hidTouchRead(&touch);
        bool tDown = (kDown & KEY_TOUCH) != 0;
        bool tHeld = (kHeld & KEY_TOUCH) != 0;
        bool tUp   = (kUp & KEY_TOUCH) != 0;
        if (tDown || tHeld) {
            lastTouchX = touch.px;
            lastTouchY = touch.py;
        }

        /* Update Animations (60 FPS) */
        if (cardEnter < 1.0f) {
            cardEnter += 0.09f;
            if (cardEnter > 1.0f) cardEnter = 1.0f;
        }
        if (isFlipping) {
            float prev = flipProgress;
            flipProgress += 0.085f;
            if (prev < 0.5f && flipProgress >= 0.5f) {
                showAnswer = flipTarget;
            }
            if (flipProgress >= 1.0f) {
                flipProgress = 0.0f;
                isFlipping = false;
                showAnswer = flipTarget;
            }
        }
        if (isTossing) {
            tossProgress += 0.085f;
            if (tossProgress >= 1.0f) {
                finishToss();
            }
        }
        if (!dragTracking && !isTossing) {
            cardDragX *= 0.72f;
            if (fabsf(cardDragX) < 0.5f) cardDragX = 0.0f;
        }

        pressedBtnId = -1;

        /* ---- State Input Handling ---- */
        if (appState == STATE_MENU) {
            if (kDown & KEY_START) break;
            if (kDown & (KEY_DOWN | KEY_CPAD_DOWN)) menuCursor = (menuCursor + 1) % 3;
            if (kDown & (KEY_UP | KEY_CPAD_UP))     menuCursor = (menuCursor + 2) % 3;

            Rect rStart    = { 24.0f,  34.0f, 272.0f, 56.0f };
            Rect rDecks    = { 24.0f, 104.0f, 272.0f, 44.0f };
            Rect rSettings = { 24.0f, 160.0f, 272.0f, 44.0f };

            if (tHeld) {
                if (hitRect(rStart, touch.px, touch.py))         { pressedBtnId = 0; menuCursor = 0; }
                else if (hitRect(rDecks, touch.px, touch.py))    { pressedBtnId = 1; menuCursor = 1; }
                else if (hitRect(rSettings, touch.px, touch.py)) { pressedBtnId = 2; menuCursor = 2; }
            }

            bool activate = (kDown & KEY_A) != 0;
            if (tUp) {
                if (hitRect(rStart, lastTouchX, lastTouchY))         { menuCursor = 0; activate = true; }
                else if (hitRect(rDecks, lastTouchX, lastTouchY))    { menuCursor = 1; activate = true; }
                else if (hitRect(rSettings, lastTouchX, lastTouchY)) { menuCursor = 2; activate = true; }
            }

            if (activate) {
                if (menuCursor == 0) {
                    startStudySession(false);
                } else if (menuCursor == 1) {
                    scanAllDecks();
                    deckCursor = activeDeckIdx;
                    if (deckCursor >= deckCount) deckCursor = 0;
                    appState = STATE_DECKS;
                } else if (menuCursor == 2) {
                    appState = STATE_SETTINGS;
                }
            }
        } else if (appState == STATE_DECKS) {
            if (kDown & KEY_B) appState = STATE_MENU;
            if (kDown & (KEY_DOWN | KEY_CPAD_DOWN)) {
                if (deckCursor + 1 < deckCount) deckCursor++;
            }
            if (kDown & (KEY_UP | KEY_CPAD_UP)) {
                if (deckCursor > 0) deckCursor--;
            }
            if (deckCursor < deckScroll) deckScroll = deckCursor;
            if (deckCursor >= deckScroll + 3) deckScroll = deckCursor - 2;

            Rect rBack = { 12.0f, 10.0f, 74.0f, 26.0f };
            if (tUp && hitRect(rBack, lastTouchX, lastTouchY)) {
                appState = STATE_MENU;
            } else if (tUp) {
                for (int row = 0; row < 3; row++) {
                    int idx = deckScroll + row;
                    if (idx >= deckCount) break;
                    Rect r = { 18.0f, 48.0f + (float)row * 56.0f, 284.0f, 46.0f };
                    if (hitRect(r, lastTouchX, lastTouchY)) {
                        deckCursor = idx;
                        activateDeck(idx);
                        appState = STATE_MENU;
                        break;
                    }
                }
            } else if (kDown & KEY_A) {
                activateDeck(deckCursor);
                appState = STATE_MENU;
            }
        } else if (appState == STATE_SETTINGS) {
            if (kDown & KEY_B) appState = STATE_MENU;
            if (kDown & (KEY_DOWN | KEY_CPAD_DOWN)) settingsCursor = (settingsCursor + 1) % 3;
            if (kDown & (KEY_UP | KEY_CPAD_UP))     settingsCursor = (settingsCursor + 2) % 3;

            Rect rBack = { 12.0f, 10.0f, 74.0f, 26.0f };
            Rect r0 = { 18.0f,  48.0f, 284.0f, 44.0f };
            Rect r1 = { 18.0f, 102.0f, 284.0f, 44.0f };
            Rect r2 = { 18.0f, 156.0f, 284.0f, 44.0f };

            bool toggle = (kDown & (KEY_A | KEY_LEFT | KEY_RIGHT)) != 0;
            if (tUp) {
                if (hitRect(rBack, lastTouchX, lastTouchY)) {
                    appState = STATE_MENU;
                } else if (hitRect(r0, lastTouchX, lastTouchY)) { settingsCursor = 0; toggle = true; }
                else if (hitRect(r1, lastTouchX, lastTouchY))    { settingsCursor = 1; toggle = true; }
                else if (hitRect(r2, lastTouchX, lastTouchY))    { settingsCursor = 2; toggle = true; }
            }
            if (toggle) {
                if (settingsCursor == 0) optPaperTheme = !optPaperTheme;
                else if (settingsCursor == 1) optShuffle = !optShuffle;
                else if (settingsCursor == 2) optReverse = !optReverse;
            }
        } else if (appState == STATE_STUDY) {
            if (kDown & KEY_START) {
                appState = STATE_MENU;
            } else if (kDown & KEY_SELECT) {
                startStudySession(true);
            } else if (!isFlipping && !isTossing) {
                Rect rMenu    = { 10.0f, 8.0f, 70.0f, 26.0f };
                Rect rShuffle = { 238.0f, 8.0f, 72.0f, 26.0f };
                Rect rFlip    = { 22.0f, 54.0f, 276.0f, 124.0f };
                Rect rRepeat  = { 18.0f,  68.0f, 136.0f, 90.0f };
                Rect rKnown   = { 166.0f, 68.0f, 136.0f, 90.0f };
                Rect rBackQ   = { 86.0f, 174.0f, 148.0f, 32.0f };

                /* Button press feedback & live swipe drag tracking */
                if (tDown) {
                    dragStartX = touch.px;
                    dragStartY = touch.py;
                    dragMoved = false;
                    dragTracking = (showAnswer && touch.py > 38);
                }
                if (tHeld) {
                    if (dragTracking) {
                        float dx = (float)((int)touch.px - (int)dragStartX);
                        if (fabsf(dx) > 12.0f) dragMoved = true;
                        cardDragX = clampf(dx * 0.65f, -110.0f, 110.0f);
                    }
                    if (!dragMoved) {
                        if (!showAnswer && hitRect(rFlip, touch.px, touch.py)) pressedBtnId = 10;
                        else if (showAnswer && hitRect(rRepeat, touch.px, touch.py)) pressedBtnId = 11;
                        else if (showAnswer && hitRect(rKnown, touch.px, touch.py))  pressedBtnId = 12;
                    }
                }
                if (tUp) {
                    float dx = (float)((int)lastTouchX - (int)dragStartX);
                    bool didSwipe = false;
                    if (dragTracking && fabsf(dx) > 48.0f) {
                        triggerToss(dx > 0.0f ? 1 : -1);
                        didSwipe = true;
                    }
                    dragTracking = false;

                    if (!didSwipe && !dragMoved) {
                        if (hitRect(rMenu, lastTouchX, lastTouchY)) {
                            appState = STATE_MENU;
                        } else if (hitRect(rShuffle, lastTouchX, lastTouchY)) {
                            startStudySession(true);
                        } else if (!showAnswer) {
                            if (hitRect(rFlip, lastTouchX, lastTouchY)) triggerFlip();
                        } else {
                            if (hitRect(rKnown, lastTouchX, lastTouchY))       triggerToss(1);
                            else if (hitRect(rRepeat, lastTouchX, lastTouchY)) triggerToss(-1);
                            else if (hitRect(rBackQ, lastTouchX, lastTouchY))  triggerFlip();
                        }
                    }
                }

                /* Physical hardware buttons */
                if (!showAnswer) {
                    if (kDown & (KEY_A | KEY_X)) triggerFlip();
                } else {
                    if (kDown & (KEY_A | KEY_R))      triggerToss(1);
                    else if (kDown & (KEY_B | KEY_L)) triggerToss(-1);
                    else if (kDown & KEY_X)           triggerFlip();
                }
            }
        } else if (appState == STATE_SUMMARY) {
            Rect rAgain   = { 24.0f,  28.0f, 272.0f, 54.0f };
            Rect rShuffle = { 24.0f,  96.0f, 272.0f, 48.0f };
            Rect rMenu    = { 24.0f, 158.0f, 272.0f, 48.0f };

            if (tHeld) {
                if (hitRect(rAgain, touch.px, touch.py))        pressedBtnId = 20;
                else if (hitRect(rShuffle, touch.px, touch.py)) pressedBtnId = 21;
                else if (hitRect(rMenu, touch.px, touch.py))    pressedBtnId = 22;
            }
            if ((kDown & KEY_A) || (tUp && hitRect(rAgain, lastTouchX, lastTouchY))) {
                startStudySession(false);
            } else if ((kDown & KEY_Y) || (tUp && hitRect(rShuffle, lastTouchX, lastTouchY))) {
                startStudySession(true);
            } else if ((kDown & (KEY_B | KEY_START)) || (tUp && hitRect(rMenu, lastTouchX, lastTouchY))) {
                appState = STATE_MENU;
            }
        }

        /* ---- Frame Render ---- */
        C2D_TextBufClear(dynBuf);
        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);

        C2D_TargetClear(top, C2D_Color32(0x0D, 0x13, 0x1D, 0xFF));
        C2D_SceneBegin(top);
        switch (appState) {
            case STATE_MENU:     renderMenuTop(dynBuf);     break;
            case STATE_DECKS:    renderDecksTop(dynBuf);    break;
            case STATE_SETTINGS: renderSettingsTop(dynBuf); break;
            case STATE_STUDY:    renderStudyTop(dynBuf);    break;
            case STATE_SUMMARY:  renderSummaryTop(dynBuf);  break;
        }

        C2D_TargetClear(bottom, C2D_Color32(0x0D, 0x13, 0x1D, 0xFF));
        C2D_SceneBegin(bottom);
        switch (appState) {
            case STATE_MENU:     renderMenuBottom(dynBuf);     break;
            case STATE_DECKS:    renderDecksBottom(dynBuf);    break;
            case STATE_SETTINGS: renderSettingsBottom(dynBuf); break;
            case STATE_STUDY:    renderStudyBottom(dynBuf);    break;
            case STATE_SUMMARY:  renderSummaryBottom(dynBuf);  break;
        }

        C3D_FrameEnd(0);
    }

    C2D_TextBufDelete(dynBuf);
    C2D_Fini();
    C3D_Fini();
    gfxExit();
    return 0;
}
