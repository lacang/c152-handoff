#include <M5GFX.h>

void setup();
void loop();

int main(int, char**) {
  auto run = [](bool* running) {
    setup();
    while (*running) {
      loop();
      lgfx::delay(1);
    }
    return 0;
  };
  return lgfx::Panel_sdl::main(run, 16);
}
