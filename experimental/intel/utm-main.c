extern void qemu_init(int, char **);
extern int qemu_main_loop(void);
extern void qemu_cleanup(int);
int main(int argc, char **argv) {
    qemu_init(argc, argv);
    int status = qemu_main_loop();
    qemu_cleanup(status);
    return status;
}
