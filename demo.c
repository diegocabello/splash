/* main knows nothing about splash. It only shows that the real program ran. */
#include <stdio.h>

int main(int argc, char **argv)
{
    printf("REAL PROGRAM RAN:");
    for (int i = 0; i < argc; i++) printf(" [%s]", argv[i]);
    putchar('\n');
    return 0;
}
