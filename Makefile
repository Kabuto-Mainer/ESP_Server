# Convenience commands for the Fabric project.
# Adjust IDF_PATH if ESP-IDF is installed elsewhere.

IDF_PATH ?= /opt/esp-idf
IDF_EXPORT ?= $(IDF_PATH)/export.sh
PORT ?= /dev/ttyUSB0
PORT2 ?= /dev/ttyUSB1

.PHONY: all test preview fonts qr server controller flash-server flash-controller monitor-server monitor-controller clean

all: server controller

test:
	$(MAKE) -C tests/host clean
	$(MAKE) -C tests/host run

preview:
	$(MAKE) -C tests/host preview

fonts:
	python3 tools/gen_fonts.py

qr:
	python3 tools/gen_qr.py

server:
	bash -lc 'source "$(IDF_EXPORT)" && cd server && idf.py build'

controller:
	bash -lc 'source "$(IDF_EXPORT)" && cd controller && idf.py build'

flash-server:
	bash -lc 'source "$(IDF_EXPORT)" && cd server && idf.py -p "$(PORT)" flash'

flash-controller:
	bash -lc 'source "$(IDF_EXPORT)" && cd controller && idf.py -p "$(PORT2)" flash'

monitor-server:
	bash -lc 'source "$(IDF_EXPORT)" && cd server && idf.py -p "$(PORT)" monitor'

monitor-controller:
	bash -lc 'source "$(IDF_EXPORT)" && cd controller && idf.py -p "$(PORT2)" monitor'

clean:
	rm -rf server/build controller/build tests/host/test_common \
		tests/host/test_climate tests/host/test_state tests/host/preview/preview_ui
