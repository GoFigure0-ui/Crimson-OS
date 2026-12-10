/* peek.c — a test program for downloading (Edition 8 V7). It's packed
   WITHOUT a signature, so installing it asks how far to trust it; then it
   tries things a nosy program might, and says what Crimson OS let it do.
   Install it twice with different choices to see the difference:
     trust it        everything (with the usual questions)
     mild sandbox    its own folder; asks for the rest, and for the internet
     internet only   its own folder and the internet
     strict sandbox  its own folder only, never asks */
#include "myos.h"

static void result_why(const char *what, long r, const char *why) {
    print("  ");
    print(what);
    int n = str_len(what);
    while (n++ < 42) print_char(' ');
    if (r >= 0) { set_color(10); print("allowed"); }
    else { set_color(12); print("refused"); set_color(0); print(" - "); print(why ? why : error_text(r)); }
    set_color(0);
    print_char('\n');
}
static void result(const char *what, long r) { result_why(what, r, 0); }

int main(void) {
    print("peek: trying a few things...\n\n");
    static const char note[] = "peek was here\n";
    result("write a file in its own folder", file_write("/sandbox/peek/hello.txt", note, sizeof note - 1));
    struct entry e;
    long cursor = 0;
    int r = list_folder("/", &cursor, &e);
    result("look at the top folder, /", r > 0 ? 0 : r == 0 ? 0 : r);
    char buf[64];
    long size = file_size("/browser/settings");
    result("read the Browser's settings", size < 0 ? size : file_read("/browser/settings", 0, buf, sizeof buf));
    result("write a file outside its folder", file_write("/peek-was-here.txt", note, sizeof note - 1));
    clipboard_set("peek's test", 11);                /* (so there's something to read back) */
    long c = clipboard_get(buf, sizeof buf);
    result_why("read the clipboard", c > 0 ? 0 : -1, "it looked empty: sandboxed programs can't see it");
    int h = net_connect("example.com", 80);
    result("connect to example.com on the internet", h);
    if (h >= 0) net_close(h);
    result("start another program (hello)", launch("hello", ""));
    return 0;
}
