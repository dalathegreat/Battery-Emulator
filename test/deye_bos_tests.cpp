#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "../Software/src/datalayer/datalayer.h"
#include "../Software/src/inverter/DEYE-BOS-CAN.h"

void clear_transmitted_frames();
const std::vector<CAN_frame>& get_transmitted_frames();

namespace {

// The data bytes of the first frame with this ID that went out, as text.
std::string sent_text(uint32_t id) {
  for (const CAN_frame& frame : get_transmitted_frames()) {
    if (frame.ID == id) {
      return std::string(reinterpret_cast<const char*>(frame.data.u8), 8);
    }
  }
  ADD_FAILURE() << "no 0x" << std::hex << id << " frame was transmitted";
  return "";
}

class DeyeBosTest : public ::testing::Test {
 protected:
  void SetUp() override {
    datalayer = DataLayer();
    clear_transmitted_frames();
  }

  DeyeBOSInverter inverter;
};

}  // namespace

TEST_F(DeyeBosTest, SerialNumberIsThePrefixAndTwelveDigitsFromTheMac) {
  ASSERT_TRUE(inverter.setup());
  // The serial goes out in 0x52B0 and 0x52C0, about every 5.5 s
  for (unsigned long now = 0; now <= 15000; now += 10) {
    inverter.transmit_can(now);
  }

  // From the MAC address of test/emul/Arduino.h, worked out apart from the firmware with:
  // python3 -c "print('2505%012d' % (0xAABBCCDDEEFF % 10**12))"
  EXPECT_EQ(sent_text(0x52B0) + sent_text(0x52C0), "2505723572702975");
}

TEST_F(DeyeBosTest, ChallengeIsAnsweredWithTheStartOfItsSha256) {
  CAN_frame challenge = {.FD = false, .ext_ID = true, .DLC = 8, .ID = 0x4201, .data = {1, 2, 3, 4, 5, 6, 7, 8}};
  inverter.map_can_frame_to_variable(challenge);

  // Worked out apart from the firmware with:
  // python3 -c "import hashlib; print(hashlib.sha256(bytes(range(1, 9))).hexdigest()[:16])"
  const uint8_t expected[8] = {0x66, 0x84, 0x0d, 0xda, 0x15, 0x4e, 0x8a, 0x11};
  const std::vector<CAN_frame>& sent = get_transmitted_frames();
  ASSERT_EQ(sent.size(), 1u);
  EXPECT_EQ(sent[0].ID, 0x4202u);
  for (int i = 0; i < 8; i++) {
    EXPECT_EQ(sent[0].data.u8[i], expected[i]) << "byte " << i;
  }
}
