# Документация QEMU по подключению NVMe и настройке пространств имён.
# https://www.qemu.org/docs/master/system/devices/nvme.html
# The EFI boot drive stays on ide.0. NVMe is a separate PCI function.
NVME_SCRATCH := disks/nvme.raw
# Сохраняем старый образ даже если первым делом запустили make clean.
.PHONY: preserve-nvme
preserve-nvme:
	@set -e; old="$(OBJDIR)/nvme.raw"; \
	if test -f "$$old"; then \
	    mkdir -p $(dir $(NVME_SCRATCH)); \
	    mv -nT "$$old" "$(NVME_SCRATCH)"; \
	    if test -f "$$old"; then \
	        echo "Both NVMe images exist. Move $$old manually."; exit 1; \
	    fi; \
	fi
clean: preserve-nvme
NVME_MONITOR_IMAGE := $(or $(NVME_IMAGE),$(NVME_SCRATCH))
$(NVME_SCRATCH): | preserve-nvme
	@mkdir -p $(@D)
	test -e $@ || truncate -s 16M $@

ifeq ($(NVME_MONITOR),1)
INIT_CFLAGS += -DNVME_MONITOR
endif

# Regular JOS boots may opt in to a raw data image. The test runner always
# supplies its own temporary image, even if NVME_IMAGE is set by the user.
ifneq ($(NVME_TEST),1)
ifneq ($(NVME_IMAGE),)
QEMUOPTS += -drive if=none,format=raw,id=josdata,file="$(NVME_IMAGE)" \
            -device nvme,addr=04.0,serial=JOS0001,drive=josdata
endif
endif

.PHONY: qemu-nvme qemu-nvme-gdb gdb-nvme
qemu-nvme qemu-nvme-gdb: $(NVME_MONITOR_IMAGE)
	$(MAKE) NVME_MONITOR=1 NVME_IMAGE="$(NVME_MONITOR_IMAGE)" D=1 $(subst qemu-nvme,qemu-nox,$@)

gdb-nvme:
	gdb -nx $(OBJDIR)/kern/kernel -x .gdbinit -ex 'thbreak nvme_attach' -ex continue -ex next

.PHONY: test-nvme test-nvme-gdb nvme-run-tests
test-nvme:
	$(MAKE) NVME_TEST=1 nvme-run-tests

test-nvme-gdb:
	$(MAKE) NVME_TEST=1 NVME_DEBUG=1 D=1 nvme-run-tests

nvme-run-tests: $(IMAGES) pre-qemu
	python3 tests/nvme_qemu.py $(QEMU) -display none $(QEMUOPTS) \
	    -device isa-debug-exit,iobase=0xf4,iosize=4 $(if $(NVME_DEBUG),-S)

LLVM_CONFIG ?= llvm-config-18
.PHONY: test-nvme-kasan
test-nvme-kasan:
	$(MAKE) JOSLLVM=1 CLANGPREFIX="$$($(LLVM_CONFIG) --bindir)/" LD=ld \
	    KUBSAN=1 NVME_KASAN=1 NVME_TEST=1 nvme-run-tests

.PHONY: test-nvme-san
test-nvme-san:
	@mkdir -p $(OBJDIR)/tests
	$(NCC) -std=gnu11 -g -O1 -Wall -Werror -fno-omit-frame-pointer -no-pie \
	    -fsanitize=address,undefined -fno-sanitize-recover=all -DJOS_KERNEL -I. \
	    kern/nvme.c tests/nvme_host.c -o $(OBJDIR)/tests/nvme_host
	@set -e; for scenario in read max empty metadata not-ready timeout error cid; do \
	    $(OBJDIR)/tests/nvme_host $$scenario; echo "NVMe $$scenario passed"; \
	done

# Каждая проверка создаёт временный диск и повторно запускает QEMU с тем же образом.
.PHONY: test-fs-nvme test-fs-nvme-kasan
test-fs-nvme test-fs-nvme-kasan: $(JOS_LOADER)
	python3 tests/fs/nvme.py --arch $(or $(ARCHS),X64) $(if $(filter test-fs-nvme-kasan,$@),--kasan)
