// Core 2 leaf with 32-bit spills below RSP.
unsigned caller(unsigned x) {
    volatile unsigned a = x;
    volatile unsigned b = x + 5;
    return a ^ b;
}
