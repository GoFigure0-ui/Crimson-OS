/* guess.c — guess the number between 1 and 100. */
#include "myos.h"

int main(void) {
    int secret = (int)(random_number() % 100) + 1;
    int tries = 0;
    print("I'm thinking of a number between 1 and 100. (Ctrl+C gives up.)\n");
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
            return 0;
        }
    }
}
