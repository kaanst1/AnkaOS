// kabuk: AnkaOS'un kullanıcı modunda (ring 3) çalışan komut satırı.
//
// Kernel'e sadece sistem çağrılarıyla erişir. Dosya komutları burada yazılı; programları
// ön planda ya da arka planda (&) başlatır. Kernel'e özgü komutları (mark, disk, demo, open...)
// kcmd sistem çağrısıyla kernel'e iletir. Dosyaların görevleri: kabuk.h
#include "kabuk.h"

char line[LINE_MAX + 1];
size_t line_len;
char *history[HIST_MAX];
int hist_count;

struct job jobs[MAX_JOBS];
int job_serial;

void color(uint32_t c) { set_color(c); }

int last_status;             // son komutun çıkış kodu ($?); && ve || buna bakar
bool exit_requested;         // exit komutu: betik/kabuk biter
bool aborted;                // Ctrl+C ile kesildi: döngü ve betik durur
char **posv;                 // konumsal argümanlar: $0 $1 ... (betik ya da -c)
int posc;
long last_bg_pid;
bool interactive;

void error(const char *cmd, const char *what, long err) {
    last_status = 1;
    color(RENK_KIRMIZI);
    eprintf("%s: %s: %s\n", cmd, what, strerror(err));     // standart hata: 2> ile yönlendirilebilir
    color(RENK_NORMAL);
}

int main(int argc, char **argv) {
    anka_ignore_epipe = true;   // borunun okuyanı kalsa da kabuk çalışmaya devam etmeli
    if (!getenv("EV")) var_assign("EV", "/ev", true);   // ev dizini (~); programlar da görür
    posv = argv;
    posc = argc;
    // Betik ya da -c: etkileşimsiz
    if (argc >= 3 && !strcmp(argv[1], "-c")) {
        static char *pv[MAX_ARGS + 2];
        pv[0] = "kabuk";
        posc = 1;
        for (int i = 3; i < argc && posc < MAX_ARGS + 1; i++) pv[posc++] = argv[i];
        posv = pv;
        run_text(argv[2]);
        return last_status;
    }
    if (argc >= 2) {
        posv = argv + 1;                                // $0 betiğin yolu
        posc = argc - 1;
        return run_file(argv[1]);
    }

    interactive = true;
    load_history();
    color(RENK_TURUNCU); printf("kabuk");
    color(RENK_NORMAL);  printf(": AnkaOS'un kullanıcı modunda (ring 3) çalışan kabuğu. Görev #%ld.\n", getpid());
    printf("Komutlar için "); color(RENK_TURUNCU); printf("help"); color(RENK_NORMAL);
    printf(", Mark ile konuşmak için "); color(RENK_MAVI); printf("mark"); color(RENK_NORMAL); printf(" yaz.\n\n");
    struct anka_stat rc;
    if (stat("/ev/.kabukrc", &rc) == 0) { run_file("/ev/.kabukrc"); exit_requested = false; aborted = false; }

    for (;;) {
        check_jobs();
        prompt();
        if (!read_line()) { last_status = 130; continue; }
        add_history();
        static char copy[LINE_MAX + 1];
        memcpy(copy, line, line_len + 1);       // line, çalışan komut sırasında değişmesin
        aborted = false;
        run_text(copy);
        if (exit_requested) break;
    }
    printf("Güle güle!\n");
    return last_status;
}

