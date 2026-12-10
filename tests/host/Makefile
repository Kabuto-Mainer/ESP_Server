CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O2 -g
COMMON := ../../fabric_common
CTRL := ../../controller/main
STUBS := stubs

.PHONY: all run clean preview

all: test_common test_climate test_state

test_common: test_common.c $(COMMON)/fabric_proto.c $(COMMON)/fabric_json.c
	$(CC) $(CFLAGS) -I$(COMMON)/include -o $@ test_common.c \
		$(COMMON)/fabric_proto.c $(COMMON)/fabric_json.c

test_climate: test_climate.c $(CTRL)/climate.c
	$(CC) $(CFLAGS) -I$(STUBS) -I$(CTRL) -I$(COMMON)/include -o $@ \
		test_climate.c $(CTRL)/climate.c -lm

test_state: test_state.c ../../server/main/app_state.c
	$(CC) $(CFLAGS) -I$(STUBS) -I../../server/main -I$(COMMON)/include \
		-o $@ test_state.c ../../server/main/app_state.c \
		$(COMMON)/fabric_proto.c $(COMMON)/fabric_json.c

run: all
	./test_common
	./test_climate
	./test_state | python3 check_state.py

preview: preview/preview_ui
	./preview/preview_ui /tmp/opencode/ui_actual.ppm 0

preview/preview_ui: preview/preview_main.c preview/fake_display.c \
		../../server/main/display.c ../../server/main/ui.c \
		../../server/main/font_data.c ../../server/main/qr_ap.c \
		$(COMMON)/fabric_proto.c $(COMMON)/fabric_json.c
	$(CC) $(CFLAGS) -I$(STUBS) -Ipreview/stubs -I../../server/main \
		-I$(COMMON)/include -o $@ preview/preview_main.c \
		preview/fake_display.c ../../server/main/display.c \
		../../server/main/ui.c ../../server/main/font_data.c \
		../../server/main/qr_ap.c $(COMMON)/fabric_proto.c \
		$(COMMON)/fabric_json.c -lm

clean:
	rm -f test_common test_climate test_state preview/preview_ui
