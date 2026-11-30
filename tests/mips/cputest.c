// Runs on the emulated CPU. Results go to RESULTS[], completion flag to DONE.
#define RESULTS ((volatile unsigned int*)0x00100000)
#define DONE (*(volatile unsigned int*)0x000FFFF0)

static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

static unsigned int crc32(const unsigned char* p, int n) {
    unsigned int c = 0xFFFFFFFF;
    for (int i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320 & -(c & 1));
    }
    return ~c;
}

struct S { char a; short b; int c; } __attribute__((packed));

__asm__(".section .text.start\n"
        ".globl _start\n"
        "_start:\n"
        "  lui $sp, 0x001F\n"
        "  jal main\n"
        "  nop\n"
        "1: b 1b\n"
        "  nop\n"
        ".text\n");

static unsigned char msg[] = "The quick brown fox jumps over the lazy dog";
volatile int fib_n = 20;
volatile int msg_len = 43;

int main(void) {
    int i = 0;
    RESULTS[i++] = fib(fib_n);                    // 6765
    RESULTS[i++] = crc32(msg, msg_len);           // 0x414FA339
    volatile int a = -1234567, b = 89;
    RESULTS[i++] = a / b;                         // -13871
    RESULTS[i++] = a % b;                         // -48
    RESULTS[i++] = (unsigned)a >> 7;
    RESULTS[i++] = a >> 7;
    volatile unsigned long long x = 0x123456789ABCDEFULL, y = 0xFEDCBA987654321ULL;
    unsigned long long m = x * 3 + y;
    RESULTS[i++] = (unsigned)m;
    RESULTS[i++] = (unsigned)(m >> 32);
    static struct S s = {1, 0x1234, 0x56789ABC};  // unaligned access via LWL/LWR
    volatile struct S* ps = &s;
    RESULTS[i++] = ps->c;
    RESULTS[i++] = ps->b;
    volatile unsigned char buf[16];
    for (int k = 0; k < 16; k++) buf[k] = k * 7;
    unsigned sum = 0;
    for (int k = 0; k < 16; k++) sum = sum * 31 + buf[k];
    RESULTS[i++] = sum;
    RESULTS[i++] = 0xC0FFEE;
    DONE = i;
    return 0;
}
