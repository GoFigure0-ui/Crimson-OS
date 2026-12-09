/* tree.c — shows a folder and everything inside it, as a tree.
   Try: tree, or tree /scripts */
#include "myos.h"

static long files, folders, bytes;

static void walk(const char *path, int depth) {
    long cursor = 0;
    struct entry e;
    while (list_folder(path, &cursor, &e) == 1) {
        for (int i = 0; i < depth; i++) print("|   ");
        print("|-- ");
        if (e.is_dir) {
            set_color(11); print(e.name); print("/"); set_color(0); print("\n");
            folders++;
            /* The path of the folder inside: path + "/" + name. */
            int pl = str_len(path), nl = str_len(e.name);
            char *inner = malloc(pl + nl + 2);
            if (!inner) { print("(out of memory)\n"); return; }
            int k = 0;
            for (int i = 0; i < pl; i++) inner[k++] = path[i];
            if (pl && path[pl - 1] != '/') inner[k++] = '/';
            for (int i = 0; i < nl; i++) inner[k++] = e.name[i];
            inner[k] = 0;
            walk(inner, depth + 1);
            free(inner);
        } else {
            print(e.name); print("  ("); print_num(e.size); print(" bytes)\n");
            files++;
            bytes += e.size;
        }
    }
}

int main(int argc, char **argv) {
    const char *start = argc > 1 ? argv[1] : ".";
    if (argc > 1 && !is_folder(start)) { print(start); print(": not a folder\n"); return 1; }
    print(argc > 1 ? start : "(this folder)");
    print("\n");
    walk(argc > 1 ? start : "", 0);
    print_num(folders); print(folders == 1 ? " folder, " : " folders, ");
    print_num(files); print(files == 1 ? " file, " : " files, ");
    print_num(bytes); print(" bytes\n");
    return 0;
}
