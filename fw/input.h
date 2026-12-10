#ifndef INPUT_H
#define INPUT_H

enum { MK_UP = 0x100, MK_DOWN, MK_LEFT, MK_RIGHT, MK_ENTER, MK_ESC, MK_BACK };
#define MK_KEY 0x200            // | Amiga raw code: a key captured for the controls menu

#define MISC_RGB15K      0x02   // VGA connector: 15 kHz RGB, csync on hsync (SCART)
#define MISC_DVI         0x04
#define MISC_REBOOT_NEXT 0x80

void input_init(void);
void input_poll(void);
void input_release_all(void);
int  input_menu_key(void);
void input_menu_push(int k);
int  input_take_menu_toggle(void);
void input_menu_toggle(void);                    // as the menu key does (Start + Z on a pad)
int  input_take_reset(void);
void input_capture(int on);                      // menu: deliver the next key as MK_KEY | code
uint16_t input_pad(void);                         // keyboard pad 1, Mega Drive order
extern uint8_t keymap[12];                       // (0.67) the key for each pad 1 button (Amiga code, 0xFF none)
extern const uint8_t key_default[12];
const char *key_name(uint8_t code);

#endif
