// kabuk: dosyalar arası ortak tanımlar.
//   ana.c       genel durum, main (etkileşimli döngü, betik ve -c kipleri)
//   satir.c     satır düzenleme, geçmiş, Tab tamamlama
//   ayristir.c  kelimelere bölme, tırnaklar, değişkenler, $(( )), $( )
//   komutlar.c  kabuk komutları (ls, cd, cat, test...), program başlatma, yardım
//   boru.c      boru hatları ve yönlendirmeler (| < > >> 2> 2>&1)
//   betik.c     ; && ||, if/for/while/case, fonksiyonlar, betik dosyaları, source
#ifndef KABUK_H
#define KABUK_H
#include "anka.h"

#define LINE_MAX  600       // bayt (UTF-8)
#define HIST_MAX  200
#define HIST_FILE "/ev/.kabuk_gecmis"   // etkileşimli kabuğun kalıcı geçmişi
#define MAX_ARGS  16
#define MAX_JOBS  8
#define MAX_VARS  48

#define RENK_YOL  0x7FD1AE

// ---- genel durum (ana.c) ----
extern char line[LINE_MAX + 1];         // düzenlenen komut satırı
extern size_t line_len;
extern char *history[HIST_MAX];
extern int hist_count;

#define JOB_PIDS 8
// pid: işin ana programı ($!); rest: boru hattının diğer aşamaları (hepsi toplanınca iş biter)
struct job { long pid; int num; char name[32]; bool used; bool main_done; long code; long rest[JOB_PIDS]; int nrest; };
extern struct job jobs[MAX_JOBS];       // arka plan işleri (&)
extern int job_serial;
int add_job(long pid, const long *rest, int nrest, const char *name);

extern int last_status;                 // son komutun çıkış kodu ($?); && ve || buna bakar
extern bool exit_requested;             // exit komutu: betik/kabuk biter
extern bool aborted;                    // Ctrl+C ile kesildi: döngü ve betik durur
extern char **posv;                     // konumsal argümanlar: $0 $1 ... (betik ya da -c)
extern int posc;
extern long last_bg_pid;                // $! : son arka plan programı
extern bool errexit, xtrace;            // set -e (betikte başarısız komut betiği bitirir), set -x (komutları yaz)
extern int cond_depth;                  // if/while/until koşulu içinde: set -e ve ERR tuzağı uygulanmaz
enum { TRAP_EXIT, TRAP_ERR, TRAP_INT, TRAP_N };
extern char *traps[TRAP_N];             // trap 'komut' EXIT|ERR|INT
void run_trap(int which);
int cmd_trap(int argc, char **argv);
extern bool interactive;                // istemli kip (betik ve -c değil)

void color(uint32_t c);
void error(const char *cmd, const char *what, long err);    // "komut: ne: hata" (stderr), $? = 1

// ---- satir.c ----
void prompt(void);
bool read_line(void);                   // false: Ctrl+C
void add_history(void);
void add_history_text(const char *s, size_t n);           // çok satırlı girişin tek satırlık hâli
void load_history(void);                // HIST_FILE'dan (etkileşimli kabuk açılırken)
void clear_history(void);               // history -c

// ---- ayristir.c ----
// İşleçler sabit işaretçilerdir (tırnaklı ">" metindir): argv[i] == op_out
extern char op_pipe[], op_in[], op_hstr[], op_out[], op_app[], op_bg[], op_err[], op_err_app[], op_err_out[];
extern char tokbuf[4096];
extern const char *tok_error;

struct kvar { char name[32]; char *value; };
extern struct kvar vars[MAX_VARS];
extern int nvars;

bool var_char(char c, bool first);
const char *var_get(const char *name);                       // kabuk değişkeni, yoksa ortam
void var_unset(const char *name);
bool var_assign(const char *name, const char *value, bool export);
bool is_assignment(const char *t);                           // "AD=..." mi
bool is_op(const char *t);
bool word_end(const char *s);
size_t subst_end(const char *s);                             // "$(" ile eşleşen ')' konumu, yoksa 0
int tokenize(const char *s, char **argv);                    // < 0: tok_error

// ---- komutlar.c ----
extern const char *builtins[][2];                            // { ad, açıklama } (help, Tab)
extern const size_t num_builtins;
// Program arama sırası: /bin (sistem, her açılışta initrd'den), /programlar (kur ile kurulanlar; kalıcı)
#define NUM_PROG_DIRS 2
extern const char *const prog_dirs[NUM_PROG_DIRS];
void print_padded(const char *s, const char *suffix, size_t width);
void check_jobs(void);
int exec_argv(const char *path, char **argv, int argc, char **out, const char **exec_path);
bool program_path(const char *name, char *path, size_t size);
bool execute(int argc, char **argv);                         // false: exit
bool run_internal(int argc, char **argv);                    // false: böyle bir kabuk/çekirdek komutu yok

// ---- boru.c ----
void run_pipeline(char **tok, int ntok);

// ---- betik.c ----
void run_text(const char *text);                             // satır ya da betik metni
bool open_blocks(const char *text);                          // kapanmamış if/for/while/case/{ var mı
char *heredoc_fold(const char *text, int *open);             // << gövdelerini <<< "..." yapar (malloc); open: sonlandırıcısı eksik belge sayısı
int run_file(const char *path);                              // source / betik dosyası; çıkış kodu
extern bool returning;                                       // return: fonksiyon gövdesi biter
bool is_func(const char *name);
bool call_func(int argc, char **argv);                       // argv[0] fonksiyonsa çalıştırır
// Fonksiyonu alt kabukta çalıştıracak, kendini silen geçici betik (tanımlar + değişkenler + çağrı)
bool func_script(int argc, char **argv, char *path, size_t psz);
bool unset_func(const char *name);
void list_funcs(void);                                       // set: tanımlı fonksiyonlar
int cmd_return(int argc, char **argv);                       // çıkış kodu
int cmd_local(int argc, char **argv);
int cmd_read(int argc, char **argv);                         // komutlar.c

#endif
