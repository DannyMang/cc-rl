#include <stdint.h>

#define CC_MAGIC 0x4c524343u
#define CC_MAX_PADS 4
#define CC_CMD_STEP 0
#define CC_CMD_QUIT 1

struct cc_frame {
    uint32_t magic, slot, w, h;
    uint64_t frame, vtime_ns;
};

struct cc_pad {
    int16_t axes[6];
    uint32_t buttons;
};

struct cc_act {
    uint32_t magic, cmd, repeat, flags;
    struct cc_pad pads[CC_MAX_PADS];
};
