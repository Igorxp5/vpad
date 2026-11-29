/* test_main.c - unit test runner. Registers every module's suite. */
#include "test.h"

unsigned t_ran;
unsigned t_passed;
unsigned t_failed;
unsigned t_skipped;

void suite_config(void);
void suite_config_edit(void);
void suite_util(void);
void suite_log(void);
void suite_identity(void);
void suite_ipc(void);
void suite_hotplug(void);
void suite_mapping(void);
void suite_policy(void);
void suite_slot(void);
void suite_source(void);
void suite_sink(void);
void suite_ff(void);
void suite_wizard(void);
void suite_keyinput(void);

int main(void)
{
    suite_config();
    suite_config_edit();
    suite_util();
    suite_log();
    suite_identity();
    suite_ipc();
    suite_hotplug();
    suite_mapping();
    suite_policy();
    suite_slot();
    suite_source();
    suite_sink();
    suite_ff();
    suite_wizard();
    suite_keyinput();

    printf("SUMMARY ran=%u passed=%u skipped=%u failed=%u\n", t_ran, t_passed,
           t_skipped, t_failed);
    return (t_failed > 0u) ? 1 : 0;
}
