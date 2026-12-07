# Build: ./build.sh [EP=4|5|6]  (runs this Makefile in the libogc2 container; without EP all three games are built)
ifeq ($(strip $(DEVKITPPC)),)
$(error "DEVKITPPC not set; use ./build.sh")
endif
include $(DEVKITPRO)/libogc2/gamecube_rules

EP      ?= 4
ifeq ($(filter $(EP),4 5 6),)
$(error "EP must be 4, 5 or 6")
endif
TARGET  := keen$(EP)
BUILD   := build/ep$(EP)
OMNI    := omnispeak/src
DEFS    := -DWITH_KEEN$(EP)=1 -DKEEN_DIR='"/apps/keen$(EP)"' -DGAMECUBE_PORT=1 -DFS_DEFAULT_KEEN_PATH='"."'
CFLAGS  := -MMD -MP -g -O2 -std=gnu99 -Wall -Wno-unused-parameter -Wno-unused-variable $(MACHDEP) \
           -I$(LIBOGC_INC) -I$(OMNI) -Isrc $(DEFS)
LDFLAGS := -g $(MACHDEP) -Wl,-Map,$(TARGET).map
LIBS    := -lfat -laesnd -logc -lm
ifdef DEBUG_HEAP
CFLAGS  += -DDEBUG_HEAP=1 -fno-builtin-malloc
LDFLAGS += -Wl,--wrap=malloc,--wrap=free,--wrap=calloc,--wrap=realloc
endif
SRCS    := $(filter-out $(OMNI)/ck_us_2.c,$(wildcard $(OMNI)/*.c)) $(wildcard $(OMNI)/opl/*.c) $(filter-out $(if $(DEBUG_HEAP),,src/dbg_heap.c),$(wildcard src/*.c))  # ck_us_2.c is #included by id_us_2.c
OBJS    := $(patsubst %.c,$(BUILD)/%.o,$(SRCS))

all: $(TARGET).dol
# ck_main.c defines main(); gc_main.c is the real entry point
$(BUILD)/$(OMNI)/ck_main.o: CFLAGS += -Dmain=omni_main
$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(TARGET).elf: $(OBJS)
	$(CC) $(OBJS) $(LDFLAGS) -L$(LIBOGC_LIB) $(LIBS) -o $@
-include $(OBJS:.o=.d)
clean:
	rm -rf build *.elf *.dol *.map
