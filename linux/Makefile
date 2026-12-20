# Linux command-line port of Rufus
CC      ?= gcc
SRC     := ../src
BUILD   := build
BIN     := rufus-cli
RESDIR  ?= $(abspath ../res)

CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -D_FILE_OFFSET_BITS=64 -D_GNU_SOURCE
CPPFLAGS += -Icdio-config -I. -I$(SRC)/libcdio -I$(SRC)/libcdio/driver -I$(SRC)/ms-sys/inc \
            -I$(SRC)/syslinux/libfat -I$(SRC)/syslinux/libinstaller -I$(SRC)/syslinux/win \
            -DRUFUS_RES_DIR='"$(RESDIR)"'

OWN_SRC := main.c util.c device.c disk.c image.c iso.c boot.c freedos.c file.c
VENDOR  := $(addprefix $(SRC)/ms-sys/, br.c fat12.c fat16.c fat32.c ntfs.c partition_info.c) \
           $(addprefix $(SRC)/libcdio/driver/, disc.c ds.c logging.c memory.c read.c sector.c \
                       track.c util.c _cdio_stdio.c _cdio_stream.c utf8.c) \
           $(addprefix $(SRC)/libcdio/iso9660/, iso9660.c iso9660_fs.c rock.c xa.c) \
           $(addprefix $(SRC)/libcdio/udf/, udf.c udf_file.c udf_fs.c udf_time.c filemode.c) \
           $(addprefix $(SRC)/syslinux/libfat/, cache.c dumpdir.c fatchain.c open.c searchdir.c) \
           $(addprefix $(SRC)/syslinux/libinstaller/, fs.c setadv.c syslxmod.c)

OWN_OBJ    := $(OWN_SRC:%.c=$(BUILD)/%.o)
VENDOR_OBJ := $(VENDOR:$(SRC)/%.c=$(BUILD)/src/%.o)

GUI     := rufus-gui
# The GUI is only built where the GTK 4 development files are installed
HAVE_GTK := $(shell pkg-config --exists gtk4 && echo yes)

all: $(BIN) $(if $(HAVE_GTK),$(GUI))

$(GUI): gui.c
	$(CC) $(CFLAGS) -Wall -Wextra $(shell pkg-config --cflags gtk4) $(LDFLAGS) -o $@ $< $(shell pkg-config --libs gtk4)

$(BIN): $(OWN_OBJ) $(VENDOR_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^

$(BUILD)/%.o: %.c common.h cdio-config/config.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DHAVE_CONFIG_H -include cdio-config/config.h -Wall -Wextra -c -o $@ $<

# Vendored code is built as upstream does, without extra warnings
$(BUILD)/src/%.o: $(SRC)/%.c cdio-config/config.h
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DHAVE_CONFIG_H -include mm_malloc.h -w -c -o $@ $<

clean:
	rm -rf $(BUILD) $(BIN) $(GUI)

.PHONY: all clean
