// kabuk: boru hatları ve yönlendirmeler.
#include "kabuk.h"

// ---- boru hatları: a | b | c > dosya ---------------------------------------------
// Her aşama program, fonksiyon ya da kabuk/çekirdek komutu olabilir (ilk aşama bu kabukta, sonrakiler alt kabukta).
// "> dosya" boru hattının sonuna 'yaz dosya' programı eklenerek yapılır; "< dosya" ise başına
// 'oku dosya' (ilk aşamanın girişi ona bağlı boru olur; kabuk komutu/fonksiyonsa set_stdin ile).
// "<<< metin" (ve betik.c'nin ona çevirdiği "<< SON" belgesi): metin geçici dosyaya yazılır,
// 'oku -s' onu okuyup siler.

#define MAX_STAGES 6

void run_pipeline(char **tok, int ntok) {
    ctrl_c_pressed();                 // istemde basılmış eski Ctrl+C bu komutları kesmesin
    last_status = 2;                  // sözdizimi hatasıyla erken dönülürse
    char **stage_argv[MAX_STAGES + 1];
    int stage_argc[MAX_STAGES + 1], n = 0;
    char *yaz_argv[4] = { "yaz", NULL, NULL, NULL };

    // Standart hata yönlendirmeleri (hattın herhangi bir yerinde, tüm hatta uygulanır)
    const char *err_file = NULL, *in_file = NULL, *in_text = NULL;
    bool seen_pipe = false;
    bool err_app = false, err_to_out = false, bg = false;
    int m = 0;
    for (int i = 0; i < ntok; i++) {
        if (tok[i] == op_err || tok[i] == op_err_app) {
            if (i + 1 >= ntok || is_op(tok[i + 1])) { eprintf("Kullanım: komut 2> dosya\n"); return; }
            err_file = tok[i + 1];
            err_app = tok[i] == op_err_app;
            i++;
            continue;
        }
        if (tok[i] == op_in || tok[i] == op_hstr) {
            bool hs = tok[i] == op_hstr;
            if (i + 1 >= ntok || is_op(tok[i + 1])) { eprintf(hs ? "Kullanım: komut <<< metin\n" : "Kullanım: komut < dosya\n"); return; }
            if (seen_pipe) { eprintf("kabuk: %s sadece boru hattının ilk komutunda kullanılabilir\n", hs ? "<<" : "<"); return; }
            if (hs) { in_text = tok[++i]; in_file = NULL; }     // son yönlendirme geçerli (sh gibi)
            else { in_file = tok[++i]; in_text = NULL; }
            continue;
        }
        if (tok[i] == op_pipe) seen_pipe = true;
        if (tok[i] == op_err_out) { err_to_out = true; continue; }
        if (tok[i] == op_bg) {
            if (i != ntok - 1) { eprintf("kabuk: & komutun sonunda olmalı\n"); return; }
            bg = true;
            continue;
        }
        tok[m++] = tok[i];
    }
    ntok = m;
    if (!ntok) { eprintf("Boru hattı sözdizimi hatası\n"); return; }

    // Aşamalara böl ve sondaki yönlendirmeyi ayır
    int start = 0;
    for (int i = 0; i <= ntok; i++) {
        bool end = i == ntok || tok[i] == op_pipe || tok[i] == op_out || tok[i] == op_app;
        if (!end) continue;
        if (i == start || n == MAX_STAGES) { printf("Boru hattı sözdizimi hatası\n"); return; }
        stage_argv[n] = &tok[start];
        stage_argc[n++] = i - start;
        if (i < ntok && (tok[i] == op_out || tok[i] == op_app)) {
            if (i + 2 != ntok) { eprintf("Kullanım: komut > dosya (dosya adı en sonda)\n"); return; }
            yaz_argv[1] = tok[i + 1];
            yaz_argv[2] = tok[i] == op_app ? "-a" : NULL;
            stage_argv[n] = yaz_argv;
            stage_argc[n++] = tok[i] == op_app ? 3 : 2;
            break;
        }
        start = i + 1;
    }

    char paths[MAX_STAGES + 1][300];
    // Fonksiyonlar: ilk aşamada bu kabukta (kabuk komutları gibi); sonraki aşamalarda ve arka planda
    // tanımları taşıyan geçici betikle ayrı bir kabuk sürecinde
    bool func[MAX_STAGES + 1] = { false };
    for (int i = 0; i < n; i++) func[i] = stage_argv[i] != yaz_argv && is_func(stage_argv[i][0]);
    bool internal0 = func[0] ? !bg : !program_path(stage_argv[0][0], paths[0], sizeof paths[0]);
    for (int i = 0; i < n; i++)
        if (stage_argc[i] > MAX_ARGS) {
            eprintf("kabuk: %s: çok fazla argüman: %d (en fazla %d; boşluklu metni tırnak içine alın)\n",
                    stage_argv[i][0], stage_argc[i] - 1, MAX_ARGS - 1);
            last_status = 2;
            return;
        }
    // Sonraki aşamalardaki kabuk komutları (cat, echo, printf, read, test...) da fonksiyonlar gibi
    // alt kabukta çalışır (değişiklikleri bu kabuğa yansımaz, sh gibi); bilinmeyen ad orada hata verir
    for (int i = 1; i < n; i++)
        if (!func[i] && !program_path(stage_argv[i][0], paths[i], sizeof paths[i])) func[i] = true;

    // < dosya: 'oku dosya' sürecinden gelen boru (dosya yoksa hiçbir aşama başlamaz, sh gibi)
    int in_fd = -1;
    long in_pid = -1;
    char tmp[64];
    if (in_text) {
        static int seq;
        snprintf(tmp, sizeof tmp, "/tmp/.kabuk_belge_%ld_%d", getpid(), seq++);
        size_t l = strlen(in_text);
        char *b = malloc(l + 1);
        long r = b ? 0 : E_BELLEK;
        if (b) {
            memcpy(b, in_text, l);
            b[l] = '\n';
            r = file_write(tmp, b, l + 1, false);
            free(b);
        }
        if (r < 0) { error("kabuk", tmp, r); return; }
        in_file = tmp;
    }
    if (in_file) {
        struct anka_stat st;
        char op[300];
        int ip[2];
        if (stat(in_file, &st) < 0) { error("kabuk", in_file, E_YOK); return; }
        if (st.type == 1) { color(RENK_KIRMIZI); eprintf("kabuk: %s: bir dizin\n", in_file); color(RENK_NORMAL); last_status = 1; return; }
        if (!program_path("oku", op, sizeof op) || pipe(ip) < 0) {
            eprintf("kabuk: %s için boru kurulamadı\n", in_text ? "<<" : "<");
            if (in_text) unlink(tmp, false);
            return;
        }
        char *oa[4] = { "oku", in_text ? "-s" : (char *)in_file, in_text ? tmp : NULL, NULL };
        in_pid = spawn_io(op, oa, in_text ? 3 : 2, -1, ip[1]);
        close(ip[1]);
        if (in_pid < 0) { close(ip[0]); if (in_text) unlink(tmp, false); error("oku", in_file, in_pid); return; }
        in_fd = ip[0];
    }

    int pipes[MAX_STAGES][2];
    for (int i = 0; i < n - 1; i++) {
        if (pipe(pipes[i]) < 0) { printf("pipe oluşturulamadı\n"); if (in_fd >= 0) { close(in_fd); wait_pid(in_pid, true); } return; }
    }
    // 2> dosya: hata çıktısını bir 'yaz' sürecine boru ile ver; aşamalar kabuğun stderr'ini devralır
    int ep[2] = { -1, -1 };
    int prev_err = -100;              // geri yüklenecek hata çıktısı (betik kendi 2> altında olabilir)
    long err_pid = -1;
    if (err_file) {
        char yp[300];
        char *ea[4] = { "yaz", (char *)err_file, err_app ? "-a" : NULL, NULL };
        if (!program_path("yaz", yp, sizeof yp) || pipe(ep) < 0) { eprintf("kabuk: 2> için boru kurulamadı\n"); goto fail_in; }
        err_pid = spawn_io(yp, ea, err_app ? 3 : 2, ep[0], -1);
        close(ep[0]);
        if (err_pid < 0) { close(ep[1]); error("yaz", err_file, err_pid); goto fail_in; }
        prev_err = set_stderr(ep[1]);
    } else if (err_to_out) {
        prev_err = set_stderr(-2);
    }

    long pids[MAX_STAGES + 1];
    int codes[MAX_STAGES + 1] = { 0 };
    int alive = 0;
    for (int i = internal0 ? 1 : 0; i < n; i++) {
        int in = i > 0 ? pipes[i - 1][0] : in_fd, out = i < n - 1 ? pipes[i][1] : -1;
        // spawn argümanları kendi dizisi olsun (stage_argv tok'un içini gösteriyor; uzunluk kadar kopya)
        char *args[MAX_ARGS + 2];
        const char *xpath;
        int ac;
        char script[64];
        if (func[i]) {
            // kabuk <betik> $1 $2 ...: grup ({ }) içindeki $1 dıştaki kabuğunkidir
            if (!program_path("kabuk", paths[i], sizeof paths[i]) || !func_script(stage_argc[i], stage_argv[i], script, sizeof script)) {
                eprintf("kabuk: %s: alt kabuk hazırlanamadı\n", stage_argv[i][0]);
                pids[i] = -1;
                continue;
            }
            args[0] = "kabuk";
            args[1] = script;
            ac = 2;
            for (int k = 1; k < posc && ac < MAX_ARGS; k++) args[ac++] = posv[k];
            args[ac] = NULL;
            xpath = paths[i];
        } else ac = exec_argv(paths[i], stage_argv[i], stage_argc[i], args, &xpath);
        pids[i] = ac < 0 ? -1 : spawn_io(xpath, args, ac, in, out);
        if (pids[i] < 0 && func[i]) unlink(script, false);
        if (pids[i] < 0 && ac >= 0) error(stage_argv[i][0], "başlatılamadı", pids[i]);
        else alive++;
    }
    // Çocuklara verilen uçların kendi kopyalarını kapat: yoksa okuyanlar hiç EOF görmez
    for (int i = 0; i < n - 1; i++) {
        close(pipes[i][0]);
        if (!(internal0 && i == 0)) close(pipes[i][1]);
    }
    if (in_fd >= 0 && !internal0) { close(in_fd); in_fd = -1; }
    // İlk aşama bu kabukta çalışınca tokbuf ezilebilir: sonra gereken adları önceden al
    char first_name[32], last_name[32];
    snprintf(first_name, sizeof first_name, "%s", stage_argv[0][0]);
    snprintf(last_name, sizeof last_name, "%s", stage_argv[n - 1][0]);
    if (internal0) {
        int out = n > 1 ? pipes[0][1] : -1;
        int prev_out = out >= 0 ? set_stdout(out) : -100;
        int prev_in = in_fd >= 0 ? set_stdin(in_fd) : -100;
        if (func[0]) call_func(stage_argc[0], stage_argv[0]);
        else if (!run_internal(stage_argc[0], stage_argv[0])) {
            last_status = 127;
            color(RENK_KIRMIZI); eprintf("Bilinmeyen komut: %s\n", stage_argv[0][0]); color(RENK_NORMAL);
        }
        codes[0] = last_status;
        if (prev_out != -100) set_stdout(prev_out);
        if (prev_in != -100) set_stdin(prev_in);
        if (in_fd >= 0) { close(in_fd); in_fd = -1; }   // okunmayan kısım: 'oku' boru kırıldı görüp çıkar
        if (out >= 0) close(out);     // yazan uç kapandı: sonraki aşama EOF görür
    }
    if (prev_err != -100) set_stderr(prev_err);
    if (ep[1] >= 0) close(ep[1]);     // hata borusunun kabuktaki ucu: aşamalar bitince 'yaz' EOF görür

    // Arka plan (... &): beklemeden iş olarak kaydet. Kabuk komutuyla başlayan hatta o aşama
    // yukarıda kabuğun içinde çalıştı; geri kalanlar (yönlendirmenin 'yaz'ı dahil) arka planda.
    if (bg) {
        long main_pid = pids[n - 1] > 0 && !(internal0 && n == 1) ? pids[n - 1] : err_pid;
        long rest[JOB_PIDS];
        int nrest = 0;
        for (int i = internal0 ? 1 : 0; i < n - 1; i++) if (pids[i] > 0 && nrest < JOB_PIDS) rest[nrest++] = pids[i];
        if (err_pid > 0 && err_pid != main_pid && nrest < JOB_PIDS) rest[nrest++] = err_pid;
        if (in_pid > 0 && nrest < JOB_PIDS) rest[nrest++] = in_pid;
        if (main_pid <= 0) { if (in_pid > 0) wait_pid(in_pid, true); last_status = internal0 ? last_status : 126; return; }
        char name[32];
        snprintf(name, sizeof name, "%s%s", first_name, n > 1 ? " | ..." : "");
        last_bg_pid = main_pid;
        last_status = 0;
        int num = add_job(main_pid, rest, nrest, name);
        if (num < 0) eprintf("Çok fazla arka plan işi; bu iş izlenmeden çalışacak\n");
        else if (interactive) { color(RENK_SOLUK); printf("[iş %d] #%ld arka planda\n", num, main_pid); color(RENK_NORMAL); }
        return;
    }

    // Hepsini bekle; Ctrl+C hepsini durdurur
    bool interrupted = false;
    bool done[MAX_STAGES + 1] = { false };
    while (alive > 0) {
        if (!interrupted && ctrl_c_pressed()) {
            interrupted = true;
            for (int i = 0; i < n; i++) if (!done[i] && !(internal0 && i == 0) && pids[i] > 0) kill(pids[i]);
            if (in_pid > 0) kill(in_pid);
        }
        for (int i = internal0 ? 1 : 0; i < n; i++) {
            if (done[i] || pids[i] < 0) continue;
            long r = wait_pid(pids[i], false);
            if (r == E_CALISIYOR) continue;
            done[i] = true;
            codes[i] = (int)r;
            alive--;
        }
        if (alive) child_wait(5);     // bir aşama bitince hemen uyanır (5 ms: Ctrl+C yoklaması)
    }
    if (err_pid > 0) wait_pid(err_pid, true);    // hata dosyası tamamen yazılsın
    if (in_pid > 0) wait_pid(in_pid, true);      // okuyanlar bitti: boru kırıldı ya da hepsi yazıldı
    if (interrupted) { while (key_ready()) read_key(); printf("^C\n"); }
    int last = codes[n - 1];
    last_status = interrupted ? 130 : last;
    if (interrupted) aborted = true;
    if (last != 0 && last != 141 && !interrupted && !(internal0 && n == 1)) {   // kabuk komutu hatasını zaten yazdı
        color(RENK_SOLUK); eprintf("[%s çıkış kodu %d]\n", last_name, last); color(RENK_NORMAL);
    }
    return;

fail_in:                              // aşamalar başlamadan vazgeçildi: kurulan borular ve 'oku'
    for (int i = 0; i < n - 1; i++) { close(pipes[i][0]); close(pipes[i][1]); }
    if (in_fd >= 0) { close(in_fd); wait_pid(in_pid, true); }
}

