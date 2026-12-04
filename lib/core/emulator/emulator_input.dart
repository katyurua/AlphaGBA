/// GBA / GBC / GB 标准按键位定义（与 mGBA GBAInput bit 位一一对应）
enum GbaButton {
  a(1 << 0),
  b(1 << 1),
  select(1 << 2),
  start(1 << 3),
  right(1 << 4),
  left(1 << 5),
  up(1 << 6),
  down(1 << 7),
  r(1 << 8),
  l(1 << 9);

  final int bitMask;
  const GbaButton(this.bitMask);
}

/// 模拟器输入抽象接口
abstract class EmulatorInput {
  int get currentMask;
  void setButtonState(GbaButton button, bool pressed);
  void setKeyMask(int mask);
  void releaseAll();
}
