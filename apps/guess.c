/* guess.c — guess the number between 1 and 100. The best score is kept in
   the file /guess.best, so it's still there after a restart (on a disk). */
#include "myos.h"

#define BEST_FILE "/guess.best"

static long best_score(void) {
    char text[16] = {0};
    long n = file_read(BEST_FILE, 0, text, sizeof text - 1);
    return n > 0 ? str_to_num(text) : 0;
}

static long save_best(long tries) {
    char text[16];
    int i = 15;
    text[i] = 0;
    do { text[--i] = (char)('0' + tries % 10); tries /= 10; } while (tries);
    return file_write(BEST_FILE, text + i, 15 - i);
}

int main(void) {
    int secret = (int)(random_number() % 100) + 1;
    int tries = 0;
    long best = best_score();
    print("I'm thinking of a number between 1 and 100. (Ctrl+C gives up.)\n");
    if (best) { print("The best so far: "); print_num(best); print(best == 1 ? " try.\n" : " tries.\n"); }
    for (;;) {
        char line[16];
        print("Your guess: ");
        read_line(line, sizeof line);
        if (!line[0]) continue;
        long g = str_to_num(line);
        tries++;
        if (g < secret)      print("Higher!\n");
        else if (g > secret) print("Lower!\n");
        else {
            set_color(10);
            print("Yes! It was ");
            print_num(secret);
            print(". You got it in ");
            print_num(tries);
            print(tries == 1 ? " try.\n" : " tries.\n");
            set_color(7);
            if (!best || tries < best) {
                long e = save_best(tries);
                if (e < 0) { print("(Couldn't save the score: "); print(error_text(e)); print(".)\n"); }
                else print("That's a new best score!\n");
            }
            return 0;
        }
    }
}
