# Finte build.
#   make all        host simulator + bootable x86_64 kernel
#   make test       core self-tests
#   make bench      microbenchmarks
#   make qemu       boot the kernel in QEMU (serial on stdio)
#   make qemu-test  boot the kernel and verify the log

CC       ?= gcc
LD       ?= ld
OBJCOPY  ?= objcopy
QEMU     ?= qemu-system-x86_64
SMP      ?= 4
ACCEL    ?= $(shell if [ -w /dev/kvm ]; then echo "-accel kvm"; else echo "-accel tcg"; fi)
CLANG    ?= clang
LLD_LINK ?= lld-link
ARM64_CC ?= clang
ARM64_LD ?= aarch64-linux-gnu-ld
ARM64_TARGET ?= aarch64-none-elf
QEMU_ARM64 ?= qemu-system-aarch64
PYTHON   ?= python3
MUSL_CC  ?= musl-gcc
BUILD    ?= build
$(shell mkdir -p $(BUILD))
VERSION_HEADER := $(BUILD)/finte_version.h

HOST_CFLAGS ?= -std=c11 -O2 -g -Wall -Wextra -Isrc/include -I$(BUILD)
KCFLAGS := -m64 -march=x86-64 -mtune=generic -std=c11 -O2 -g -ffreestanding \
           -fno-builtin -fno-pic -fno-pie \
           -fno-stack-protector -mno-red-zone -mno-sse -mno-sse2 \
           -mgeneral-regs-only -Wall -Wextra -Isrc/include -I$(BUILD)
UEFI_CFLAGS := -target x86_64-pc-windows-msvc -c -ffreestanding \
               -fno-stack-protector -Isrc/include
UEFI_ARM64_CFLAGS := -target aarch64-pc-windows-msvc -c -ffreestanding \
                     -fno-stack-protector -Isrc/include
USER_CFLAGS := -m64 -march=x86-64 -mtune=generic -std=c11 -O2 -ffreestanding \
               -fno-builtin -fno-pic -fno-asynchronous-unwind-tables \
               -fno-unwind-tables -fno-pie -fno-stack-protector \
               -ffunction-sections -fdata-sections \
               -mno-red-zone -mno-sse -mno-sse2 -mcmodel=large -Wall -Wextra
ARM64_CFLAGS := --target=$(ARM64_TARGET) -std=c11 -O2 -g -ffreestanding \
                -fno-builtin -fno-pic -fno-pie -fno-stack-protector \
                -fno-unwind-tables -fno-asynchronous-unwind-tables \
                -mno-outline-atomics -mgeneral-regs-only -mstrict-align \
                -Wall -Wextra -Isrc/include -I$(BUILD)
ARM64_USER_CFLAGS := --target=$(ARM64_TARGET) -std=c11 -O2 -ffreestanding \
                     -fno-builtin -fno-pic -fno-pie -fno-stack-protector \
                     -fno-unwind-tables -fno-asynchronous-unwind-tables \
                     -mno-outline-atomics -mgeneral-regs-only -mstrict-align \
                     -Wall -Wextra
USER_CFLAGS += -Isrc/user -Isrc/user/lib/include
ARM64_USER_CFLAGS += -Isrc/user -Isrc/user/lib/include
# Fresco uses hardware floating point/SIMD.  Most native user code is built
# with general registers only; Fresco and its native test opt into SSE2 on
# x86_64 and FP/SIMD on arm64.  -ffp-contract=off keeps results bit-identical
# across compilers/architectures and between sequential and parallel tiles.
FRESCO_X86_CFLAGS := $(filter-out -mno-sse -mno-sse2,$(USER_CFLAGS)) \
                     -msse -msse2 -mfpmath=sse -ffp-contract=off
FRESCO_ARM64_CFLAGS := $(filter-out -mgeneral-regs-only,$(ARM64_USER_CFLAGS)) \
                       -ffp-contract=off
HOST_FRESCO_CFLAGS := -std=c11 -O2 -g -Wall -Wextra \
                      -Isrc/user/lib/include -ffp-contract=off -pthread
USER_PROGS := init ipc abi conform thread fork exec signal kill cap capexec nsprobe bad svc svc_client dyn wait cow filemap sigset job pgroup alarm cputimer fdtab vm fdchild exit block net udp stack aslr libc wc ucat echo_svc fs_svc drvhost fresco
USER_LIB_SRC := $(wildcard src/user/lib/*.c)
USER_LIB_OBJ := $(patsubst src/user/lib/%.c,$(BUILD)/libfinte/%.o,$(USER_LIB_SRC))
ARM64_USER_LIB_OBJ := $(patsubst src/user/lib/%.c,$(BUILD)/arm64/libfinte/%.o,$(USER_LIB_SRC))
AR ?= ar
ARM64_AR ?= aarch64-linux-gnu-ar
USER_ELF := $(addprefix $(BUILD)/,$(addsuffix .elf,$(USER_PROGS)))
ARM64_USER_ELF := $(addprefix $(BUILD)/arm64/,$(addsuffix .elf,$(USER_PROGS)))

HEADERS := $(wildcard src/include/finte/*.h) $(wildcard src/arch/x86_64/*.h) \
           $(wildcard src/platform/arm64/*.h)
CORE_SRC := src/core/util.c src/core/object.c src/core/cap.c src/core/arena.c src/core/channel.c \
            src/core/flow.c src/core/sched.c src/core/pathsvc.c src/core/device.c src/core/verb.c \
            src/compat/compat_runtime.c src/compat/linux_persona.c \
            src/core/demo.c src/compat/linux_guest.c src/core/selftest.c src/core/initrd.c \
            src/core/disk.c src/core/lfc1.c src/core/ext4.c src/core/ntfs.c \
            src/core/ramfs.c src/core/file.c \
            src/core/lock.c src/core/lockdep.c src/core/stress.c src/core/cas.c src/core/ansi.c src/core/watchdog.c \
            src/core/bootinfo.c src/core/pmm.c src/core/process.c src/core/service.c \
            src/core/net.c src/core/fat.c src/core/account.c
HOST_SRC := $(CORE_SRC) src/compat/linux_x86_64.c \
            src/platform/platform.c src/platform/fdt.c src/platform/acpi.c \
            src/host/hal_host.c src/host/blk_host.c src/host/process_host.c \
            src/host/main.c src/host/bench.c src/tests/test_main.c

KERNEL_SRC := $(CORE_SRC) src/compat/linux_x86_64.c src/arch/x86_64/kmain.c src/arch/x86_64/hal_x86.c \
              src/arch/x86_64/faults.c src/arch/x86_64/post.c src/arch/x86_64/libc.c \
              src/arch/x86_64/vga.c src/arch/x86_64/fb.c \
              src/arch/x86_64/input.c src/arch/x86_64/scroll.c \
              src/arch/x86_64/blk.c src/arch/x86_64/xhci.c src/arch/x86_64/timer.c src/arch/x86_64/usermode.c \
              src/arch/x86_64/process.c src/arch/x86_64/smp.c src/arch/x86_64/shell.c \
              src/arch/x86_64/pcnet.c src/arch/x86_64/iommu.c \
              src/arch/x86_64/device_platform.c \
              $(BUILD)/ap_trampoline_bin.c
KERNEL_ASM := src/arch/x86_64/context.S src/arch/x86_64/faults.S src/arch/x86_64/entry64.S \
              src/arch/x86_64/usermode.S src/arch/x86_64/timer.S
KERNEL_OBJ := $(patsubst %.c,$(BUILD)/kobj/%.o,$(KERNEL_SRC)) \
              $(patsubst %.S,$(BUILD)/kobj/asm/%.o,$(KERNEL_ASM))

ARM64_SRC := $(CORE_SRC) src/compat/linux_stub.c \
             src/platform/platform.c src/platform/fdt.c src/platform/acpi.c \
             src/platform/arm64/gic.c src/platform/arm64/smmu.c \
             src/platform/arm64/device_platform.c \
             src/drivers/virtio_blk.c \
             src/arch/arm64/kmain_arm64.c src/arch/arm64/hal_arm64.c \
             src/arch/arm64/mmu.c src/arch/arm64/process.c \
             src/arch/arm64/string.c
ARM64_ASM := src/arch/arm64/entry.S src/arch/arm64/context.S \
             src/arch/arm64/ap_entry.S src/arch/arm64/usermode.S
ARM64_OBJ := $(patsubst %.c,$(BUILD)/arm64/obj/%.o,$(ARM64_SRC)) \
             $(patsubst %.S,$(BUILD)/arm64/obj/%.o,$(ARM64_ASM)) \
             $(BUILD)/arm64/obj/src/arch/arm64/initrd_blob.o

.PHONY: all host kernel kernel-elf image uefi bootloader initrd test selfcheck \
        finter finter-test fresco fresco-host-test fresco-test race race-image \
        bench demo compat docs-check qemu qemu-uefi qemu-uefi-test qemu-kernel qemu-test \
        disk-image disk-test qemu-disk-test qemu-uefi-disk-test \
        qemu-uefi-disk-iommu-test journal-test \
        ext4-write-test ntfs-write-test qemu-ntfs-write-test net-test \
        account-test net-iommu-test fat-test recovery-test sign-loader signed-images \
        update-test iommu-test install-test capacity-test linux-test linux-fixtures \
        user clean FORCE usersh-test init-test driver-test sdk sdk-test aout-test \
        arm64 arm64-test arm64-uefi-test arm64-gicv3-test arm64-smmu-test \
        arm64-driver-test arm64-multi-smmu-test arm64-uefi-smmu-test \
        arm64-uefi-driver-test arm64-disk-test arm64-uefi-disk-test \
        abi-test qemu-arm64 images iso vmware nvme-test nvme-iommu-test \
        xhci-test xhci-iommu-test

$(VERSION_HEADER): FORCE
	@mkdir -p $(BUILD)
	$(PYTHON) tools/gen_version.py $@

FORCE:

arm64: $(BUILD)/finte-arm64.elf

$(BUILD)/arm64/obj/%.o: %.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(ARM64_CC) $(ARM64_CFLAGS) -c $< -o $@

# The kernel self-check is only run during startup/tests; optimize it for size
# so the x86_64 BIOS image keeps its kernel window below 0x60000.
$(BUILD)/arm64/obj/src/core/selftest.o: src/core/selftest.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(ARM64_CC) $(ARM64_CFLAGS) -Os -c $< -o $@

$(BUILD)/arm64/obj/%.o: %.S
	@mkdir -p $(dir $@)
	$(ARM64_CC) --target=$(ARM64_TARGET) -c $< -o $@

$(BUILD)/arm64/libfinte/%.o: src/user/lib/%.c $(wildcard src/user/lib/include/*.h)
	@mkdir -p $(BUILD)/arm64/libfinte
	$(ARM64_CC) $(ARM64_USER_CFLAGS) -c $< -o $@

$(BUILD)/arm64/libfinte/fresco.o: src/user/lib/fresco.c src/user/lib/include/fresco.h
	@mkdir -p $(BUILD)/arm64/libfinte
	$(ARM64_CC) $(FRESCO_ARM64_CFLAGS) -c $< -o $@

$(BUILD)/arm64/libfinte/finter_gfx.o: src/user/lib/finter_gfx.c src/user/lib/include/fresco.h
	@mkdir -p $(BUILD)/arm64/libfinte
	$(ARM64_CC) $(FRESCO_ARM64_CFLAGS) -c $< -o $@

$(BUILD)/arm64/libfinte.a: $(ARM64_USER_LIB_OBJ)
	$(ARM64_AR) rcs $@ $^

$(BUILD)/arm64/%.elf: src/user/%.c src/user/syscall.h src/user/user_arm64.ld \
                      src/include/finte/syscall_matrix.h \
                      $(BUILD)/arm64/libfinte.a
	@mkdir -p $(BUILD)/arm64
	$(ARM64_CC) $(ARM64_USER_CFLAGS) -c $< -o $(BUILD)/arm64/$*.o
	$(ARM64_LD) -s -T src/user/user_arm64.ld -o $@ $(BUILD)/arm64/$*.o \
	  $(BUILD)/arm64/libfinte.a

$(BUILD)/arm64/fresco.elf: src/user/fresco.c src/user/syscall.h \
                           src/user/user_arm64.ld \
                           src/user/lib/include/fresco.h \
                           src/user/lib/include/thread.h \
                           $(BUILD)/arm64/libfinte.a
	@mkdir -p $(BUILD)/arm64
	$(ARM64_CC) $(FRESCO_ARM64_CFLAGS) -ffunction-sections \
	  -fdata-sections -c $< -o $(BUILD)/arm64/fresco.o
	$(ARM64_LD) -s -T src/user/user_arm64.ld -o $@ \
	  $(BUILD)/arm64/fresco.o $(BUILD)/arm64/libfinte.a

$(BUILD)/arm64/libsvc.so: src/user/libsvc.c src/user/libsvc_arm64.ld
	@mkdir -p $(BUILD)/arm64
	$(ARM64_CC) $(ARM64_USER_CFLAGS) -fPIC -c src/user/libsvc.c \
	  -o $(BUILD)/arm64/libsvc.o
	$(ARM64_LD) -shared -nostdlib -T src/user/libsvc_arm64.ld \
	  -o $@ $(BUILD)/arm64/libsvc.o

$(BUILD)/finter.elf: examples/finter/demo.finter \
                     $(wildcard examples/finter/*.finter) tools/finterc.py
	@mkdir -p $(BUILD)
	$(PYTHON) tools/finterc.py --arch x86_64 -o $@ $<

$(BUILD)/arm64/finter.elf: examples/finter/demo.finter \
                           $(wildcard examples/finter/*.finter) tools/finterc.py
	@mkdir -p $(BUILD)/arm64
	$(PYTHON) tools/finterc.py --arch arm64 -o $@ $<

finter: $(BUILD)/finter.elf $(BUILD)/arm64/finter.elf
	@echo "Finter compiler outputs: $(BUILD)/finter.elf $(BUILD)/arm64/finter.elf"

finter-test: abi-test arm64-test qemu-test
	@echo "Finter compiler and compiled programs verified on x86_64 and arm64"

$(BUILD)/arm64/initrd.bin: $(wildcard src/ramdisk/*) $(ARM64_USER_ELF) \
                           $(BUILD)/arm64/finter.elf \
                           $(BUILD)/arm64/libsvc.so tools/mkinitrd.py
	$(PYTHON) tools/mkinitrd.py --dir src/ramdisk --out $@ \
	  $(foreach p,$(USER_PROGS),--extra $(p).elf=$(BUILD)/arm64/$(p).elf) \
	  --extra finter.elf=$(BUILD)/arm64/finter.elf \
	  --extra libsvc.so=$(BUILD)/arm64/libsvc.so

$(BUILD)/arm64/initrd_blob.c: $(BUILD)/arm64/initrd.bin tools/mkbinarray.py
	$(PYTHON) tools/mkbinarray.py $< $@ initrd_bin

$(BUILD)/arm64/obj/src/arch/arm64/initrd_blob.o: $(BUILD)/arm64/initrd_blob.c
	@mkdir -p $(dir $@)
	$(ARM64_CC) $(ARM64_CFLAGS) -c $< -o $@

$(BUILD)/finte-arm64.elf: $(ARM64_OBJ) src/arch/arm64/kernel.ld
	$(ARM64_LD) -T src/arch/arm64/kernel.ld -o $@ $(ARM64_OBJ)

# Dedicated arm64 SMMUv3 driver-host kernel: embed the driver policy marker so
# init runs the ring-3 edu driver host under QEMU virt,highmem=off,iommu=smmuv3.
$(BUILD)/arm64/initrd-driver.bin: $(wildcard src/ramdisk/*) $(ARM64_USER_ELF) \
                                  $(BUILD)/arm64/finter.elf \
                                  $(BUILD)/arm64/libsvc.so \
                                  $(BUILD)/use-driver-policy.marker tools/mkinitrd.py
	$(PYTHON) tools/mkinitrd.py --dir src/ramdisk --out $@ \
	  $(foreach p,$(USER_PROGS),--extra $(p).elf=$(BUILD)/arm64/$(p).elf) \
	  --extra finter.elf=$(BUILD)/arm64/finter.elf \
	  --extra libsvc.so=$(BUILD)/arm64/libsvc.so \
	  --extra use-driver-policy=$(BUILD)/use-driver-policy.marker

$(BUILD)/arm64/initrd_driver_blob.c: $(BUILD)/arm64/initrd-driver.bin tools/mkbinarray.py
	$(PYTHON) tools/mkbinarray.py $< $@ initrd_bin

$(BUILD)/arm64/obj/src/arch/arm64/initrd_driver_blob.o: $(BUILD)/arm64/initrd_driver_blob.c
	@mkdir -p $(dir $@)
	$(ARM64_CC) $(ARM64_CFLAGS) -c $< -o $@

ARM64_DRIVER_OBJ := $(filter-out $(BUILD)/arm64/obj/src/arch/arm64/initrd_blob.o,$(ARM64_OBJ)) \
                    $(BUILD)/arm64/obj/src/arch/arm64/initrd_driver_blob.o

$(BUILD)/finte-arm64-driver.elf: $(ARM64_DRIVER_OBJ) src/arch/arm64/kernel.ld
	$(ARM64_LD) -T src/arch/arm64/kernel.ld -o $@ $(ARM64_DRIVER_OBJ)

arm64-test: arm64 $(BUILD)/disk-test.img $(BUILD)/swap.img
	@rm -f $(BUILD)/arm64.log
	timeout 90 $(QEMU_ARM64) -M virt -cpu cortex-a57 -m 256M -smp 4 \
	  -nographic -monitor none -no-reboot -snapshot \
	  -drive if=none,id=hd1,format=raw,file=$(BUILD)/swap.img \
	  -device virtio-blk-device,drive=hd1 \
	  -drive if=none,id=hd0,format=raw,file=$(BUILD)/disk-test.img \
	  -device virtio-blk-device,drive=hd0 \
	  -kernel $(BUILD)/finte-arm64.elf > $(BUILD)/arm64.log 2>&1 || true
	@if grep -q "arm64 self-check: PASS" $(BUILD)/arm64.log && \
	    grep -Eq "mmu: (39|48)-bit identity map enabled" $(BUILD)/arm64.log && \
	    grep -q "mmu: identity translations ok" $(BUILD)/arm64.log && \
	    grep -q "arm64 timer: gic=v2 ticks=[1-9]" $(BUILD)/arm64.log && \
	    grep -q "arm64 smp: 3 application processor(s) online, 4 cpu(s) total" $(BUILD)/arm64.log && \
	    grep -q "arm64 smp: hits=2/2/2/2" $(BUILD)/arm64.log && \
	    grep -q "arm64 smp flow: serial=OK parallel=OK fuel=OK status=OK" $(BUILD)/arm64.log && \
	    grep -Eq "arm64 smp stress: flows=4 workers=8 roundtrips=96 messages=192 allocs=192 caps=192 pages=192 cpus=[2-9] lockdep=OK status=OK" $(BUILD)/arm64.log && \
	    grep -Eq "arm64 smp stress sustained: rounds=64 flows=256 workers=512 roundtrips=6144 messages=12288 allocs=12288 caps=12288 pages=12288 cpus=[2-9] lockdep=OK status=OK" $(BUILD)/arm64.log && \
	    grep -Eq "\[post\] lockdep: locks=[1-9][0-9]* acquired=[1-9][0-9]* violations=0 self-test=OK" $(BUILD)/arm64.log && \
	    grep -q "arm64 user: init.elf PASS" $(BUILD)/arm64.log && \
	    grep -q "arm64 procs: PASS" $(BUILD)/arm64.log && \
	    grep -q "arm64 abi: PASS" $(BUILD)/arm64.log && \
	    grep -q "arm64 compat: persona=supported linux-elf=unsupported a.out32=unsupported guard=OK" $(BUILD)/arm64.log && \
	    grep -Fq "abi] space=OK user=OK conform=OK finter=OK thread=OK fresco=OK fork=OK wait=OK cow=OK filemap=OK exec=OK signal=OK sigset=OK job=OK pgroup=OK alarm=OK cputime=OK fdtab=OK vm=OK cap=OK service=OK bad=OK dyn=OK libc=OK churn=OK blocked=OK" $(BUILD)/arm64.log && \
	    grep -Fq "[conform] edges=OK" $(BUILD)/arm64.log && \
	    grep -Fq "[conform] matrix=101 arch=arm64 OK" $(BUILD)/arm64.log && \
	    grep -Fq "procs] ipc=OK isolation=OK shm=OK arena=OK time=OK preempt=OK fault=OK" $(BUILD)/arm64.log; then \
	  echo "arm64 boot test: OK"; \
	else \
	  echo "arm64 boot test: FAILED"; tail -80 $(BUILD)/arm64.log; exit 1; \
	fi

arm64-uefi-test: $(BUILD)/finte-arm64.iso $(BUILD)/disk-test.img $(BUILD)/swap.img
	bash tools/retry.sh env AAVMF_CODE=$(AAVMF_CODE) \
	  AAVMF_VARS=$(AAVMF_VARS) bash tools/qemu_arm64_uefi_test.sh

arm64-gicv3-test: arm64 $(BUILD)/disk-test.img $(BUILD)/swap.img
	bash tools/retry.sh env QEMU_ARM64=$(QEMU_ARM64) \
	  bash tools/qemu_arm64_platform_test.sh gicv3

arm64-smmu-test: arm64 $(BUILD)/disk-test.img $(BUILD)/swap.img
	bash tools/retry.sh env QEMU_ARM64=$(QEMU_ARM64) \
	  bash tools/qemu_arm64_platform_test.sh smmu

arm64-driver-test: $(BUILD)/finte-arm64-driver.elf $(BUILD)/disk-test.img $(BUILD)/swap.img
	bash tools/retry.sh env QEMU_ARM64=$(QEMU_ARM64) \
	  bash tools/qemu_arm64_driver_test.sh

# Two live dynamic SMMUv3 instances (both probed; the DTB iommu-map maps the
# edu stream to one of them) exercise multi-instance discovery/probe and
# separate event/PRI/SYNC/GERROR wired interrupt lines.
arm64-multi-smmu-test: $(BUILD)/finte-arm64-driver.elf $(BUILD)/disk-test.img $(BUILD)/swap.img
	bash tools/retry.sh env QEMU_ARM64=$(QEMU_ARM64) \
	  QEMU_ARM64_MACHINE=virt,highmem=off,gic-version=3 \
	  QEMU_ARM64_EXTRA_ARGS="-device arm-smmuv3,primary-bus=pcie.0,stage=2 -device arm-smmuv3,primary-bus=pcie.0,stage=2" \
	  EXPECT_SMMU_IRQ=148 EXPECT_SMMUS=2/2 \
	  EXPECT_SMMU_IRQLINE="arm64 smmu: irq evt=148 pri=149 sync=150 gerr=151" \
	  QEMU_ARM64_LOG=build/arm64-multi-smmu.log \
	  bash tools/qemu_arm64_driver_test.sh

arm64-uefi-smmu-test: $(BUILD)/finte-arm64.iso $(BUILD)/disk-test.img $(BUILD)/swap.img
	bash tools/retry.sh env QEMU_ARM64=$(QEMU_ARM64) \
	  QEMU_ARM64_MACHINE=virt,gic-version=3,iommu=smmuv3 \
	  EXPECT_GIC=v3 EXPECT_SMMU=probed \
	  QEMU_ARM64_UEFI_LOG=$(BUILD)/arm64-uefi-smmu.log \
	  AAVMF_CODE=$(AAVMF_CODE) AAVMF_VARS=$(AAVMF_VARS) \
	  bash tools/qemu_arm64_uefi_test.sh

arm64-uefi-driver-test: $(BUILD)/finte-arm64-driver.iso $(BUILD)/disk-test.img $(BUILD)/swap.img
	bash tools/retry.sh env QEMU_ARM64=$(QEMU_ARM64) \
	  QEMU_ARM64_MACHINE=virt,highmem=off,gic-version=3,iommu=smmuv3 \
	  QEMU_ARM64_EXTRA_ARGS="-device edu,dma_mask=0xFFFFFFFF" \
	  QEMU_ARM64_ISO=$(BUILD)/finte-arm64-driver.iso \
	  EXPECT_GIC=v3 EXPECT_SMMU=probed EXPECT_DRIVER=1 \
	  QEMU_ARM64_UEFI_LOG=$(BUILD)/arm64-uefi-driver.log \
	  AAVMF_CODE=$(AAVMF_CODE) AAVMF_VARS=$(AAVMF_VARS) \
	  bash tools/qemu_arm64_uefi_test.sh

abi-test: $(BUILD)/finte-bios.img $(BUILD)/disk-test.img $(BUILD)/swap.img
	bash tools/retry.sh bash tools/qemu_abi_test.sh

nvme-test: $(BUILD)/finte-x86_64.iso $(BUILD)/disk-test.img
	bash tools/retry.sh bash tools/qemu_nvme_test.sh

nvme-iommu-test: $(BUILD)/finte-x86_64.iso $(BUILD)/disk-test.img
	bash tools/retry.sh env NVME_IOMMU=1 bash tools/qemu_nvme_test.sh

xhci-test: $(BUILD)/finte-x86_64.iso $(BUILD)/disk-test.img
	bash tools/retry.sh bash tools/qemu_xhci_test.sh

xhci-iommu-test: $(BUILD)/finte-x86_64.iso $(BUILD)/disk-test.img
	bash tools/retry.sh env XHCI_IOMMU=1 bash tools/qemu_xhci_test.sh

arm64-disk-test: arm64 $(BUILD)/disk-test.img $(BUILD)/swap.img
	bash tools/retry.sh env QEMU_ARM64=$(QEMU_ARM64) \
	  bash tools/qemu_arm64_disk_test.sh direct

arm64-uefi-disk-test: $(BUILD)/finte-arm64.iso $(BUILD)/disk-test.img $(BUILD)/swap.img
	bash tools/retry.sh env QEMU_ARM64=$(QEMU_ARM64) \
	  AAVMF_CODE=$(AAVMF_CODE) AAVMF_VARS=$(AAVMF_VARS) \
	  bash tools/qemu_arm64_disk_test.sh uefi

qemu-arm64: arm64
	$(QEMU_ARM64) -M virt -cpu cortex-a57 -m 256M -smp 4 \
	  -nographic -monitor none -no-reboot \
	  -kernel $(BUILD)/finte-arm64.elf

all: host image

host: $(BUILD)/finte

kernel: $(BUILD)/kernel64.bin

kernel-elf: $(BUILD)/finte.elf

image: $(BUILD)/finte.img

images: $(BUILD)/finte-x86_64.img $(BUILD)/finte-x86_64.iso \
        $(BUILD)/finte-arm64.img $(BUILD)/finte-arm64.iso

vmware: images
	bash tools/mkvmware.sh

iso: $(BUILD)/finte-x86_64.iso $(BUILD)/finte-arm64.iso

uefi: $(BUILD)/uefi/BOOTX64.EFI $(BUILD)/uefi/BOOTAA64.EFI

sign-loader: uefi
	SB_KEY="$(SB_KEY)" SB_CERT="$(SB_CERT)" SBSIGN="$(SBSIGN)" \
	  SBVERIFY="$(SBVERIFY)" bash tools/sign_loader.sh

signed-images: sign-loader
	$(MAKE) images

bootloader: $(BUILD)/boot.bin $(BUILD)/stage2.bin

initrd: $(BUILD)/initrd.bin

user: $(USER_ELF) $(BUILD)/libsvc.so $(BUILD)/libfinte.a

$(BUILD)/finte: $(HOST_SRC) $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(BUILD)
	$(CC) $(HOST_CFLAGS) $(HOST_SRC) -o $@

$(BUILD)/kobj/%.o: %.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -c $< -o $@

$(BUILD)/kobj/src/core/selftest.o: src/core/selftest.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/src/core/process.o: src/core/process.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/src/core/pathsvc.o: src/core/pathsvc.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/src/core/object.o: src/core/object.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/src/core/verb.o: src/core/verb.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/src/core/channel.o: src/core/channel.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/src/core/flow.o: src/core/flow.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/src/core/sched.o: src/core/sched.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/src/core/service.o: src/core/service.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/src/core/ramfs.o: src/core/ramfs.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/src/core/lfc1.o: src/core/lfc1.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/src/core/ext4.o: src/core/ext4.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/src/core/ntfs.o: src/core/ntfs.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/src/core/disk.o: src/core/disk.c $(HEADERS) $(VERSION_HEADER)
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) -Os -c $< -o $@

$(BUILD)/kobj/asm/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) -m64 -c $< -o $@

$(BUILD)/kernel64.elf: $(KERNEL_OBJ) src/arch/x86_64/kernel64.ld
	$(LD) -m elf_x86_64 -T src/arch/x86_64/kernel64.ld -o $@ $(KERNEL_OBJ)

$(BUILD)/kernel64.bin: $(BUILD)/kernel64.elf
	$(OBJCOPY) -O binary $< $@

$(BUILD)/ap_trampoline.bin: src/arch/x86_64/ap_trampoline.S src/arch/x86_64/ap_trampoline.ld
	@mkdir -p $(BUILD)
	$(CC) -m64 -c src/arch/x86_64/ap_trampoline.S -o $(BUILD)/ap_trampoline.o
	$(LD) -m elf_x86_64 -T src/arch/x86_64/ap_trampoline.ld \
	  -o $(BUILD)/ap_trampoline.elf $(BUILD)/ap_trampoline.o
	$(OBJCOPY) -O binary $(BUILD)/ap_trampoline.elf $@

$(BUILD)/ap_trampoline_bin.c: $(BUILD)/ap_trampoline.bin tools/mkbinarray.py
	$(PYTHON) tools/mkbinarray.py $< $@ ap_trampoline_bin

$(BUILD)/boot32.o: src/arch/x86_64/boot32.S $(BUILD)/kernel64.bin
	$(CC) -m32 -c $< -o $@

$(BUILD)/finte.elf: $(BUILD)/boot32.o src/arch/x86_64/boot32.ld $(BUILD)/kernel64.bin
	$(LD) -m elf_i386 -T src/arch/x86_64/boot32.ld -o $@ $(BUILD)/boot32.o

$(BUILD)/boot.bin: src/boot/boot.S src/boot/boot.ld
	$(CC) -m32 -c $< -o $(BUILD)/boot.o
	$(LD) -m elf_i386 -T src/boot/boot.ld -o $@ $(BUILD)/boot.o

$(BUILD)/stage2.bin: src/boot/stage2.S src/boot/stage2.ld
	$(CC) -m32 -c $< -o $(BUILD)/stage2.o
	$(LD) -m elf_i386 -T src/boot/stage2.ld -o $@ $(BUILD)/stage2.o

$(BUILD)/uefi/loader.obj: src/uefi/loader.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(UEFI_CFLAGS) $< -o $@

$(BUILD)/uefi/update_sig.obj: src/uefi/update_sig.c src/uefi/update_sig.h \
                              src/uefi/update_pubkey.h
	@mkdir -p $(dir $@)
	$(CLANG) $(UEFI_CFLAGS) $< -o $@

$(BUILD)/uefi/jump.obj: src/uefi/jump.S
	@mkdir -p $(dir $@)
	$(CLANG) -target x86_64-pc-windows-msvc -c $< -o $@

$(BUILD)/uefi/BOOTX64.EFI: $(BUILD)/uefi/loader.obj \
                           $(BUILD)/uefi/update_sig.obj \
                           $(BUILD)/uefi/jump.obj
	$(LLD_LINK) /nologo /subsystem:efi_application /entry:efi_main \
	  /nodefaultlib /out:$@ $^

$(BUILD)/initrd.bin: $(wildcard src/ramdisk/*) $(USER_ELF) \
                     $(BUILD)/finter.elf $(BUILD)/libsvc.so tools/mkinitrd.py
	@mkdir -p $(BUILD)
	$(PYTHON) tools/mkinitrd.py --dir src/ramdisk --out $@ \
	  $(foreach p,$(USER_PROGS),--extra $(p).elf=$(BUILD)/$(p).elf) \
	  --extra finter.elf=$(BUILD)/finter.elf \
	  --extra libsvc.so=$(BUILD)/libsvc.so

$(BUILD)/libsvc.so: src/user/libsvc.c src/user/libsvc_x86.ld
	@mkdir -p $(BUILD)
	$(CC) $(USER_CFLAGS) -fPIC -c src/user/libsvc.c -o $(BUILD)/libsvc.o
	$(LD) -m elf_x86_64 -shared -nostdlib -T src/user/libsvc_x86.ld \
	  -o $@ $(BUILD)/libsvc.o

$(BUILD)/libfinte/%.o: src/user/lib/%.c $(wildcard src/user/lib/include/*.h)
	@mkdir -p $(BUILD)/libfinte
	$(CC) $(USER_CFLAGS) -Os -ffunction-sections -fdata-sections -c $< -o $@

$(BUILD)/libfinte/fresco.o: src/user/lib/fresco.c src/user/lib/include/fresco.h
	@mkdir -p $(BUILD)/libfinte
	$(CC) $(FRESCO_X86_CFLAGS) -Os -ffunction-sections -fdata-sections \
	  -c $< -o $@

$(BUILD)/libfinte/finter_gfx.o: src/user/lib/finter_gfx.c src/user/lib/include/fresco.h
	@mkdir -p $(BUILD)/libfinte
	$(CC) $(FRESCO_X86_CFLAGS) -Os -ffunction-sections -fdata-sections \
	  -c $< -o $@

$(BUILD)/libfinte.a: $(USER_LIB_OBJ)
	$(AR) rcs $@ $^

$(BUILD)/%.elf: src/user/%.c src/user/syscall.h src/user/user.ld \
                src/include/finte/syscall_matrix.h $(BUILD)/libfinte.a
	@mkdir -p $(BUILD)
	$(CC) $(USER_CFLAGS) -c $< -o $(BUILD)/$*.o
	$(LD) -m elf_x86_64 -s --gc-sections -z max-page-size=0x10 \
	  -T src/user/user.ld -o $@ $(BUILD)/$*.o \
	  $(BUILD)/libfinte.a

$(BUILD)/fresco.elf: src/user/fresco.c src/user/syscall.h src/user/user.ld \
                     src/user/lib/include/fresco.h \
                     src/user/lib/include/thread.h $(BUILD)/libfinte.a
	@mkdir -p $(BUILD)
	$(CC) $(FRESCO_X86_CFLAGS) -Os -ffunction-sections -fdata-sections \
	  -c $< -o $(BUILD)/fresco.o
	$(LD) -m elf_x86_64 -s --gc-sections -z max-page-size=0x10 \
	  -T src/user/user.ld -o $@ $(BUILD)/fresco.o $(BUILD)/libfinte.a

$(BUILD)/fresco_test: src/user/lib/fresco.c tools/fresco_test.c \
                      src/user/lib/include/fresco.h
	@mkdir -p $(BUILD)
	$(CC) $(HOST_FRESCO_CFLAGS) src/user/lib/fresco.c tools/fresco_test.c \
	  -o $@

fresco-host-test: $(BUILD)/fresco_test
	./$(BUILD)/fresco_test

fresco-test: fresco-host-test abi-test arm64-test
	@echo "Fresco host, x86_64 and arm64 rendering tests verified"

# Finter + Fresco racing game (pure Finter, built-in runtime in libfinte.a).
$(BUILD)/race.elf: examples/racing/race.finter tools/finterc.py \
                   $(BUILD)/libfinte.a
	@mkdir -p $(BUILD)
	$(PYTHON) tools/finterc.py --arch x86_64 \
	  --link-lib $(BUILD)/libfinte.a \
	  -o $@ $<

$(BUILD)/boot-race.marker:
	@mkdir -p $(BUILD)
	@printf 'race.elf\n' > $@

$(BUILD)/initrd-race.bin: $(wildcard src/ramdisk/*) $(BUILD)/race.elf \
                          $(BUILD)/fs_svc.elf $(BUILD)/boot-race.marker \
                          tools/mkinitrd.py
	@mkdir -p $(BUILD)
	$(PYTHON) tools/mkinitrd.py --dir src/ramdisk --out $@ \
	  --extra race.elf=$(BUILD)/race.elf \
	  --extra fs_svc.elf=$(BUILD)/fs_svc.elf \
	  --extra boot-race=$(BUILD)/boot-race.marker

$(BUILD)/finte-race.img: $(BUILD)/boot.bin $(BUILD)/stage2.bin \
                         $(BUILD)/kernel64.bin $(BUILD)/initrd-race.bin \
                         $(BUILD)/uefi/BOOTX64.EFI tools/mkimage.py
	@mkdir -p $(BUILD)
	$(PYTHON) tools/mkimage.py --boot $(BUILD)/boot.bin \
	  --stage2 $(BUILD)/stage2.bin --kernel $(BUILD)/kernel64.bin \
	  --ramdisk $(BUILD)/initrd-race.bin --efi $(BUILD)/uefi/BOOTX64.EFI \
	  --esp-size-mb 64 --out $@

race-image: $(BUILD)/finte-race.img
	@echo "Fresco Grand Prix image: $(BUILD)/finte-race.img"

race: race-image
	@echo "Run examples/racing/run.ps1 (Windows) or examples/racing/run.sh (WSL/Linux)"

$(BUILD)/finte.img: $(BUILD)/boot.bin $(BUILD)/stage2.bin $(BUILD)/kernel64.bin \
                    $(BUILD)/initrd.bin $(BUILD)/uefi/BOOTX64.EFI \
                    tools/mkimage.py tools/mkfat32.py
	$(PYTHON) tools/mkimage.py --boot $(BUILD)/boot.bin \
	  --stage2 $(BUILD)/stage2.bin --kernel $(BUILD)/kernel64.bin \
	  --ramdisk $(BUILD)/initrd.bin --efi $(BUILD)/uefi/BOOTX64.EFI \
	  --out $@

# Dedicated image that boots straight into the native user-space sh.elf.
$(BUILD)/usersh.marker:
	@mkdir -p $(BUILD)
	@printf 'sh.elf\n' > $@

$(BUILD)/initrd-usersh.bin: $(wildcard src/ramdisk/*) $(BUILD)/sh.elf \
                             $(BUILD)/ucat.elf $(BUILD)/wc.elf \
                             $(BUILD)/fs_svc.elf \
                             $(BUILD)/usersh.marker tools/mkinitrd.py
	$(PYTHON) tools/mkinitrd.py --dir src/ramdisk --out $@ \
	  --extra sh.elf=$(BUILD)/sh.elf \
	  --extra ucat.elf=$(BUILD)/ucat.elf \
	  --extra wc.elf=$(BUILD)/wc.elf \
	  --extra fs_svc.elf=$(BUILD)/fs_svc.elf \
	  --extra usersh=$(BUILD)/usersh.marker

$(BUILD)/finte-usersh.img: $(BUILD)/boot.bin $(BUILD)/stage2.bin \
                           $(BUILD)/kernel64.bin $(BUILD)/initrd-usersh.bin \
                           tools/mkimage.py
	$(PYTHON) tools/mkimage.py --boot $(BUILD)/boot.bin \
	  --stage2 $(BUILD)/stage2.bin --kernel $(BUILD)/kernel64.bin \
	  --ramdisk $(BUILD)/initrd-usersh.bin --esp-size-mb 0 \
	  --pad-to 16777216 --out $@

$(BUILD)/usersh-root-src/hello.txt: src/ramdisk/hello.txt
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/usersh-root.img: $(BUILD)/usersh-root-src/hello.txt \
                          tools/mk_lfc1_disk.py tools/mklfc1.py
	$(PYTHON) tools/mk_lfc1_disk.py --source $(BUILD)/usersh-root-src \
	  --out $@ --label USERSH --size-mb 8

usersh-test: $(BUILD)/finte-usersh.img $(BUILD)/usersh-root.img
	bash tools/retry.sh bash tools/qemu_usersh_test.sh

# Dedicated image that boots directly into the native user-space init/service
# manager (no kernel shell; boot-info marker selects the init boot path).
$(BUILD)/boot-init.marker:
	@mkdir -p $(BUILD)
	@printf 'init.elf\n' > $@

$(BUILD)/initrd-init.bin: $(wildcard src/ramdisk/*) $(BUILD)/init.elf \
                           $(BUILD)/echo_svc.elf $(BUILD)/fs_svc.elf \
                           $(BUILD)/ucat.elf \
                           $(BUILD)/boot-init.marker tools/mkinitrd.py
	$(PYTHON) tools/mkinitrd.py --dir src/ramdisk --out $@ \
	  --extra init.elf=$(BUILD)/init.elf \
	  --extra echo_svc.elf=$(BUILD)/echo_svc.elf \
	  --extra fs_svc.elf=$(BUILD)/fs_svc.elf \
	  --extra ucat.elf=$(BUILD)/ucat.elf \
	  --extra boot-init=$(BUILD)/boot-init.marker

$(BUILD)/finte-init.img: $(BUILD)/boot.bin $(BUILD)/stage2.bin \
                         $(BUILD)/kernel64.bin $(BUILD)/initrd-init.bin \
                         tools/mkimage.py
	$(PYTHON) tools/mkimage.py --boot $(BUILD)/boot.bin \
	  --stage2 $(BUILD)/stage2.bin --kernel $(BUILD)/kernel64.bin \
	  --ramdisk $(BUILD)/initrd-init.bin --esp-size-mb 0 \
	  --pad-to 16777216 --out $@

init-test: $(BUILD)/finte-init.img
	bash tools/retry.sh bash tools/qemu_init_test.sh

# Dedicated Q35 + Intel VT-d + edu driver-host image. Boots directly into the
# native init/service supervisor with the driver policy and no kernel shell.
$(BUILD)/use-driver-policy.marker:
	@mkdir -p $(BUILD)
	@printf 'driver\n' > $@

$(BUILD)/initrd-driver.bin: $(wildcard src/ramdisk/*) $(BUILD)/init.elf \
                            $(BUILD)/echo_svc.elf $(BUILD)/fs_svc.elf \
                            $(BUILD)/drvhost.elf $(BUILD)/ucat.elf \
                            $(BUILD)/boot-init.marker \
                            $(BUILD)/use-driver-policy.marker tools/mkinitrd.py
	$(PYTHON) tools/mkinitrd.py --dir src/ramdisk --out $@ \
	  --extra init.elf=$(BUILD)/init.elf \
	  --extra echo_svc.elf=$(BUILD)/echo_svc.elf \
	  --extra fs_svc.elf=$(BUILD)/fs_svc.elf \
	  --extra drvhost.elf=$(BUILD)/drvhost.elf \
	  --extra ucat.elf=$(BUILD)/ucat.elf \
	  --extra boot-init=$(BUILD)/boot-init.marker \
	  --extra use-driver-policy=$(BUILD)/use-driver-policy.marker

$(BUILD)/esp-driver.img: $(BUILD)/uefi/BOOTX64.EFI $(BUILD)/kernel64.bin \
                         $(BUILD)/initrd-driver.bin tools/mkesp.py
	$(PYTHON) tools/mkesp.py --out $@ --size-mb 16 \
	  --add EFI/BOOT/BOOTX64.EFI=$(BUILD)/uefi/BOOTX64.EFI \
	  --add EFI/FINTE/KERNEL.BIN=$(BUILD)/kernel64.bin \
	  --add EFI/FINTE/RAMDISK.BIN=$(BUILD)/initrd-driver.bin

$(BUILD)/finte-driver.iso: $(BUILD)/esp-driver.img tools/mkiso.py
	$(PYTHON) tools/mkiso.py --arch x86_64 --efi $(BUILD)/esp-driver.img \
	  --out $@

driver-test: $(BUILD)/finte-driver.iso
	bash tools/retry.sh bash tools/qemu_driver_test.sh

# Native SDK packaging and self-contained sample application test.
sdk: user arm64 $(VERSION_HEADER)
	$(PYTHON) tools/mksdk.py --out $(BUILD)/finte-sdk \
	  --x86-lib $(BUILD)/libfinte.a \
	  --arm64-lib $(BUILD)/arm64/libfinte.a \
	  --version-file $(VERSION_HEADER)

$(BUILD)/sdk_probe.elf: sdk sdk/examples/abi_probe.c tools/build_sdk_app.sh
	bash tools/build_sdk_app.sh

$(BUILD)/sdk_probe_arm64.elf: $(BUILD)/sdk_probe.elf
	@test -f $@

$(BUILD)/initrd-sdk.bin: $(wildcard src/ramdisk/*) $(BUILD)/sdk_probe.elf \
                          $(BUILD)/fs_svc.elf \
                          $(BUILD)/boot-init.marker tools/mkinitrd.py
	$(PYTHON) tools/mkinitrd.py --dir src/ramdisk --out $@ \
	  --extra init.elf=$(BUILD)/sdk_probe.elf \
	  --extra fs_svc.elf=$(BUILD)/fs_svc.elf \
	  --extra boot-init=$(BUILD)/boot-init.marker

$(BUILD)/finte-sdk.img: $(BUILD)/boot.bin $(BUILD)/stage2.bin \
                        $(BUILD)/kernel64.bin $(BUILD)/initrd-sdk.bin \
                        tools/mkimage.py
	$(PYTHON) tools/mkimage.py --boot $(BUILD)/boot.bin \
	  --stage2 $(BUILD)/stage2.bin --kernel $(BUILD)/kernel64.bin \
	  --ramdisk $(BUILD)/initrd-sdk.bin --esp-size-mb 0 \
	  --pad-to 16777216 --out $@

sdk-test: $(BUILD)/finte-sdk.img $(BUILD)/sdk_probe_arm64.elf
	bash tools/retry.sh bash tools/qemu_sdk_test.sh

# Linux 1.0 a.out compatibility image: original 1994 SLS 1.05 binaries plus
# the a.out shared runtime and a minimal generated QMAGIC probe.
AOUT_FIXTURES := tools/fixtures/linux/aout

$(BUILD)/aout_hello.elf: tools/mkaout.py tools/aout_hello.S
	$(PYTHON) tools/mkaout.py tools/aout_hello.S $@

$(BUILD)/aout_spin.elf: tools/mkaout.py tools/aout_spin.S
	$(PYTHON) tools/mkaout.py tools/aout_spin.S $@

$(BUILD)/aout_uselib.elf: tools/mkaout.py tools/aout_uselib.S
	$(PYTHON) tools/mkaout.py tools/aout_uselib.S $@

$(BUILD)/aout_badentry.elf: tools/mkaout.py tools/aout_hello.S
	$(PYTHON) tools/mkaout.py tools/aout_hello.S $@ --entry 0x2000

$(BUILD)/thinlib: tools/mkaout_lib.py
	$(PYTHON) tools/mkaout_lib.py $@

$(BUILD)/aout-root-src/hello.txt: src/ramdisk/hello.txt
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/aout-root-src/aout_hello.elf: $(BUILD)/aout_hello.elf
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/aout-root-src/aout_spin.elf: $(BUILD)/aout_spin.elf
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/aout-root-src/aout_uselib.elf: $(BUILD)/aout_uselib.elf
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/aout-root-src/aout_badentry.elf: $(BUILD)/aout_badentry.elf
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/aout-root-src/lib/thinlib: $(BUILD)/thinlib
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/aout-root-src/echo.elf: $(AOUT_FIXTURES)/echo-sls-1.05.gz
	@mkdir -p $(dir $@)
	gzip -dc $< > $@

$(BUILD)/aout-root-src/cal.elf: $(AOUT_FIXTURES)/cal-sls-1.05.gz
	@mkdir -p $(dir $@)
	gzip -dc $< > $@

$(BUILD)/aout-root-src/hexdump.elf: $(AOUT_FIXTURES)/hexdump-sls-1.05.gz
	@mkdir -p $(dir $@)
	gzip -dc $< > $@

$(BUILD)/aout-root-src/lib/ld.so: $(AOUT_FIXTURES)/ld.so-4.5.23.gz
	@mkdir -p $(dir $@)
	gzip -dc $< > $@

$(BUILD)/aout-root-src/lib/libc.so.4: $(AOUT_FIXTURES)/libc.so.4.5.23.gz
	@mkdir -p $(dir $@)
	gzip -dc $< > $@

$(BUILD)/aout-root.img: $(BUILD)/aout-root-src/hello.txt \
                        $(BUILD)/aout-root-src/aout_hello.elf \
                        $(BUILD)/aout-root-src/aout_spin.elf \
                        $(BUILD)/aout-root-src/aout_uselib.elf \
                        $(BUILD)/aout-root-src/aout_badentry.elf \
                        $(BUILD)/aout-root-src/echo.elf \
                        $(BUILD)/aout-root-src/cal.elf \
                        $(BUILD)/aout-root-src/hexdump.elf \
                        $(BUILD)/aout-root-src/lib/ld.so \
                        $(BUILD)/aout-root-src/lib/libc.so.4 \
                        $(BUILD)/aout-root-src/lib/thinlib \
                        tools/mk_lfc1_disk.py tools/mklfc1.py
	$(PYTHON) tools/mk_lfc1_disk.py --source $(BUILD)/aout-root-src \
	  --out $@ --label AOUT --size-mb 4

aout-test: $(BUILD)/finte-bios.img $(BUILD)/aout-root.img
	bash tools/retry.sh bash tools/qemu_aout_test.sh

# Linux static-pie validation image. Kept separate from the normal image so a
# cross-musl toolchain is only needed for this target.
# The CI runner's distro musl package is built with AVX, while TCG under older
# QEMU does not necessarily execute AVX. Keep two baseline static-pie fixtures
# in the tree and rebuild them explicitly with `make linux-fixtures` when a
# baseline musl-gcc is available.
MUSL_ARCH_FLAGS ?= -march=x86-64 -mtune=generic -mno-avx -mno-avx2
LINUX_FIXTURES := tools/fixtures/linux

$(BUILD)/musl_hello.elf: $(LINUX_FIXTURES)/musl_hello.elf
	@mkdir -p $(BUILD)
	cp $< $@

$(BUILD)/musl_pthread.elf: $(LINUX_FIXTURES)/musl_pthread.elf
	@mkdir -p $(BUILD)
	cp $< $@

$(BUILD)/musl_exec.elf: $(LINUX_FIXTURES)/musl_exec.elf
	@mkdir -p $(BUILD)
	cp $< $@

$(BUILD)/dyn_hello.elf: $(LINUX_FIXTURES)/dyn_hello.elf
	@mkdir -p $(BUILD)
	cp $< $@

$(BUILD)/musl_perm.elf: $(LINUX_FIXTURES)/musl_perm.elf
	@mkdir -p $(BUILD)
	cp $< $@

$(BUILD)/musl_stack.elf: $(LINUX_FIXTURES)/musl_stack.elf
	@mkdir -p $(BUILD)
	cp $< $@

$(BUILD)/musl_suid_driver.elf: $(LINUX_FIXTURES)/musl_suid_driver.elf
	@mkdir -p $(BUILD)
	cp $< $@

$(BUILD)/linux-negative.elf: tools/linux_negative.c
	@mkdir -p $(BUILD)
	$(CC) -m64 -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
	  -std=c11 -O2 -ffreestanding -fno-builtin -fno-pic -fno-pie \
	  -fno-stack-protector -nostdlib -static -no-pie \
	  -Wl,-e,_start -o $@ $<

$(BUILD)/linux-sigthread.elf: tools/linux_sigthread.c
	@mkdir -p $(BUILD)
	$(CC) -m64 -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
	  -std=c11 -O2 -ffunction-sections -fdata-sections -ffreestanding \
	  -fno-builtin -fno-pic -fno-pie -fno-stack-protector -nostdlib \
	  -static -no-pie -Wl,--gc-sections,-e,_start -o $@ $<

$(BUILD)/linux-threads.elf: tools/linux_threads.c
	@mkdir -p $(BUILD)
	$(CC) -m64 -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
	  -std=c11 -Os -fno-asynchronous-unwind-tables -fno-unwind-tables \
	  -ffunction-sections -fdata-sections -ffreestanding \
	  -fno-builtin -fno-pic -fno-pie -fno-stack-protector -nostdlib \
	  -static -no-pie -Wl,--gc-sections,-e,_start -s -o $@ $<

$(BUILD)/linux-conform.elf: tools/linux_conform.c
	@mkdir -p $(BUILD)
	$(CC) -m64 -march=x86-64 -mtune=generic -mno-avx -mno-avx2 \
	  -std=c11 -Os -fno-asynchronous-unwind-tables -fno-unwind-tables \
	  -ffunction-sections -fdata-sections -ffreestanding \
	  -fno-builtin -fno-pic -fno-pie -fno-stack-protector -nostdlib \
	  -static -no-pie -Wl,--gc-sections,-e,_start -s -o $@ $<

# One lfc1 image carries the dynamic test and the musl interpreter/libc. The
# kernel uses it through the mounted disk path for PT_INTERP loading. The same
# volume carries the permission-test files with explicit owner metadata.
$(BUILD)/linux-root.img: $(LINUX_FIXTURES)/dyn_hello.elf \
                         $(LINUX_FIXTURES)/dyn_shared.elf \
                         $(LINUX_FIXTURES)/dyn_exec.elf \
                         $(BUILD)/linux-conform.elf \
                         $(LINUX_FIXTURES)/libfoo.so \
                         $(LINUX_FIXTURES)/libbar.so \
                         $(LINUX_FIXTURES)/libc.so \
                         $(LINUX_FIXTURES)/root-owned.txt \
                         $(LINUX_FIXTURES)/user-owned.txt \
                         $(LINUX_FIXTURES)/root-only-suid.txt \
                         $(LINUX_FIXTURES)/musl_perm.elf \
                         $(LINUX_FIXTURES)/musl_fork.elf \
                         $(LINUX_FIXTURES)/musl_siginfo.elf \
                         $(LINUX_FIXTURES)/musl_net.elf \
                         $(LINUX_FIXTURES)/musl_tcp.elf \
                         $(LINUX_FIXTURES)/musl_ipv6.elf \
                         $(LINUX_FIXTURES)/musl_futex.elf \
                         $(LINUX_FIXTURES)/musl_suid.elf \
                         $(LINUX_FIXTURES)/.lfc1-meta.json \
                         tools/mklfc1.py
	rm -rf $(BUILD)/linux-root-src
	mkdir -p $(BUILD)/linux-root-src/lib $(BUILD)/linux-root-src/etc \
	  $(BUILD)/linux-root-src/opt/finte/lib
	printf 'nameserver 10.0.2.3\n' \
	  > $(BUILD)/linux-root-src/etc/resolv.conf
	printf '127.0.0.1 localhost\n::1 localhost ip6-localhost\n' \
	  > $(BUILD)/linux-root-src/etc/hosts
	printf '/opt/finte/lib:/lib\n' \
	  > $(BUILD)/linux-root-src/etc/ld-musl-x86_64.path
	cp $(LINUX_FIXTURES)/dyn_hello.elf $(BUILD)/linux-root-src/dyn_hello
	cp $(LINUX_FIXTURES)/dyn_shared.elf $(BUILD)/linux-root-src/dyn_shared
	cp $(LINUX_FIXTURES)/dyn_exec.elf $(BUILD)/linux-root-src/dyn_exec
	cp $(BUILD)/linux-conform.elf $(BUILD)/linux-root-src/linux-conform.elf
	cp $(LINUX_FIXTURES)/libc.so \
	  $(BUILD)/linux-root-src/lib/ld-musl-x86_64.so.1
	cp $(LINUX_FIXTURES)/libfoo.so $(BUILD)/linux-root-src/lib/libfoo.so
	cp $(LINUX_FIXTURES)/libbar.so \
	  $(BUILD)/linux-root-src/opt/finte/lib/libbar.so
	cp $(LINUX_FIXTURES)/root-owned.txt $(BUILD)/linux-root-src/
	cp $(LINUX_FIXTURES)/user-owned.txt $(BUILD)/linux-root-src/
	cp $(LINUX_FIXTURES)/root-only-suid.txt $(BUILD)/linux-root-src/
	cp $(LINUX_FIXTURES)/musl_perm.elf $(BUILD)/linux-root-src/
	cp $(LINUX_FIXTURES)/musl_fork.elf $(BUILD)/linux-root-src/
	cp $(LINUX_FIXTURES)/musl_siginfo.elf $(BUILD)/linux-root-src/
	cp $(LINUX_FIXTURES)/musl_net.elf $(BUILD)/linux-root-src/
	cp $(LINUX_FIXTURES)/musl_tcp.elf $(BUILD)/linux-root-src/
	cp $(LINUX_FIXTURES)/musl_ipv6.elf $(BUILD)/linux-root-src/
	cp $(LINUX_FIXTURES)/musl_futex.elf $(BUILD)/linux-root-src/
	cp $(LINUX_FIXTURES)/musl_suid.elf \
	  $(BUILD)/linux-root-src/suid-root.elf
	cp $(LINUX_FIXTURES)/.lfc1-meta.json $(BUILD)/linux-root-src/
	$(PYTHON) tools/mklfc1.py --source $(BUILD)/linux-root-src \
	  --out $@ --label LINUX --size 8388608

linux-fixtures:
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -static-pie -Os -s -o \
	  $(LINUX_FIXTURES)/musl_hello.elf tools/musl_hello.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -static-pie -Os -s -pthread -o \
	  $(LINUX_FIXTURES)/musl_pthread.elf tools/musl_pthread.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -static-pie -Os -s -o \
	  $(LINUX_FIXTURES)/musl_exec.elf tools/musl_exec.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -static-pie -Os -s -o \
	  $(LINUX_FIXTURES)/musl_perm.elf tools/musl_perm.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -static-pie -Os -s -o \
	  $(LINUX_FIXTURES)/musl_stack.elf tools/musl_stack.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -static-pie -Os -s -o \
	  $(LINUX_FIXTURES)/musl_net.elf tools/musl_net.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -static-pie -Os -s -o \
	  $(LINUX_FIXTURES)/musl_tcp.elf tools/musl_tcp_server.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -static-pie -Os -s -o \
	  $(LINUX_FIXTURES)/musl_ipv6.elf tools/musl_ipv6.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -static-pie -Os -s -pthread -o \
	  $(LINUX_FIXTURES)/musl_futex.elf tools/musl_futex_wait.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -static-pie -Os -s -o \
	  $(LINUX_FIXTURES)/musl_fork.elf tools/musl_fork_signal.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -static-pie -Os -s -o \
	  $(LINUX_FIXTURES)/musl_siginfo.elf tools/musl_siginfo.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -static-pie -Os -s -o \
	  $(LINUX_FIXTURES)/musl_suid.elf tools/musl_suid.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -static-pie -Os -s -o \
	  $(LINUX_FIXTURES)/musl_suid_driver.elf tools/musl_suid_driver.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -shared -fPIC -Wl,-soname,libfoo.so \
	  -o $(LINUX_FIXTURES)/libfoo.so tools/musl_foo.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -shared -fPIC -Wl,-soname,libbar.so \
	  -o $(LINUX_FIXTURES)/libbar.so tools/musl_bar.c
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -O2 -s \
	  -Wl,--dynamic-linker=/lib/ld-musl-x86_64.so.1 \
	  -L$(LINUX_FIXTURES) -o $(LINUX_FIXTURES)/dyn_shared.elf \
	  tools/musl_shared.c -lfoo
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -O2 -s -no-pie \
	  -Wl,--dynamic-linker=/lib/ld-musl-x86_64.so.1 \
	  -L$(LINUX_FIXTURES) -o $(LINUX_FIXTURES)/dyn_exec.elf \
	  tools/musl_exec_config.c -lbar
	$(MUSL_CC) $(MUSL_ARCH_FLAGS) -O2 -s -o \
	  $(LINUX_FIXTURES)/dyn_hello.elf tools/musl_hello.c

$(BUILD)/initrd-linux.bin: $(wildcard src/ramdisk/*) $(BUILD)/musl_hello.elf \
                           $(BUILD)/musl_pthread.elf $(BUILD)/musl_exec.elf \
                           $(BUILD)/musl_stack.elf \
                           $(BUILD)/musl_suid_driver.elf \
                           $(BUILD)/linux-negative.elf \
                           $(BUILD)/linux-sigthread.elf \
                           $(BUILD)/linux-threads.elf \
                           $(BUILD)/fs_svc.elf \
                           tools/mkinitrd.py
	$(PYTHON) tools/mkinitrd.py --dir src/ramdisk --out $@ \
	  --extra musl_hello.elf=$(BUILD)/musl_hello.elf \
	  --extra musl_pthread.elf=$(BUILD)/musl_pthread.elf \
	  --extra musl_exec.elf=$(BUILD)/musl_exec.elf \
	  --extra musl_suid_driver.elf=$(BUILD)/musl_suid_driver.elf \
	  --extra musl_stack.elf=$(BUILD)/musl_stack.elf \
	  --extra linux_negative.elf=$(BUILD)/linux-negative.elf \
	  --extra linux-sigthread.elf=$(BUILD)/linux-sigthread.elf \
	  --extra linux-threads.elf=$(BUILD)/linux-threads.elf \
	  --extra fs_svc.elf=$(BUILD)/fs_svc.elf

$(BUILD)/finte-linux.img: $(BUILD)/boot.bin $(BUILD)/stage2.bin \
                          $(BUILD)/kernel64.bin $(BUILD)/initrd-linux.bin \
                          $(BUILD)/uefi/BOOTX64.EFI tools/mkimage.py tools/mkfat32.py
	$(PYTHON) tools/mkimage.py --boot $(BUILD)/boot.bin \
	  --stage2 $(BUILD)/stage2.bin --kernel $(BUILD)/kernel64.bin \
	  --ramdisk $(BUILD)/initrd-linux.bin --efi $(BUILD)/uefi/BOOTX64.EFI \
	  --out $@

linux-test: $(BUILD)/finte-linux.img $(BUILD)/linux-root.img
	bash tools/qemu_linux_test.sh || bash tools/qemu_linux_test.sh

# A BIOS-only El Torito floppy image (1.44 MB). It contains the same stage-1,
# stage-2, kernel and ramdisk as finte.img and boots both as a QEMU floppy and
# as the ISO's floppy-emulated El Torito boot image.
$(BUILD)/finte-bios.img: $(BUILD)/boot.bin $(BUILD)/stage2.bin \
                         $(BUILD)/kernel64.bin $(BUILD)/initrd.bin \
                         tools/mkimage.py
	$(PYTHON) tools/mkimage.py --boot $(BUILD)/boot.bin \
	  --stage2 $(BUILD)/stage2.bin --kernel $(BUILD)/kernel64.bin \
	  --ramdisk $(BUILD)/initrd.bin --esp-size-mb 0 --pad-to 1474560 \
	  --out $@

# FAT16 ESPs used inside ISO images. FAT16 keeps the El Torito image below
# the 16-bit sector-count limit.
$(BUILD)/esp-x86.iso.img: $(BUILD)/uefi/BOOTX64.EFI $(BUILD)/kernel64.bin \
                          $(BUILD)/initrd.bin tools/mkesp.py
	$(PYTHON) tools/mkesp.py --out $@ --size-mb 16 \
	  --add EFI/BOOT/BOOTX64.EFI=$(BUILD)/uefi/BOOTX64.EFI \
	  --add EFI/FINTE/KERNEL.BIN=$(BUILD)/kernel64.bin \
	  --add EFI/FINTE/RAMDISK.BIN=$(BUILD)/initrd.bin

$(BUILD)/uefi/loader_arm64.obj: src/uefi/loader_arm64.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CLANG) $(UEFI_ARM64_CFLAGS) $< -o $@

$(BUILD)/uefi/BOOTAA64.EFI: $(BUILD)/uefi/loader_arm64.obj
	$(LLD_LINK) /nologo /subsystem:efi_application /entry:efi_main \
	  /nodefaultlib /machine:arm64 /out:$@ $^

$(BUILD)/esp-arm64.img: $(BUILD)/uefi/BOOTAA64.EFI $(BUILD)/finte-arm64.elf \
                        tools/mkesp.py
	$(PYTHON) tools/mkesp.py --out $@ --size-mb 16 \
	  --add EFI/BOOT/BOOTAA64.EFI=$(BUILD)/uefi/BOOTAA64.EFI \
	  --add EFI/FINTE/KERNEL.ELF=$(BUILD)/finte-arm64.elf

$(BUILD)/esp-arm64-driver.img: $(BUILD)/uefi/BOOTAA64.EFI \
                               $(BUILD)/finte-arm64-driver.elf tools/mkesp.py
	$(PYTHON) tools/mkesp.py --out $@ --size-mb 16 \
	  --add EFI/BOOT/BOOTAA64.EFI=$(BUILD)/uefi/BOOTAA64.EFI \
	  --add EFI/FINTE/KERNEL.ELF=$(BUILD)/finte-arm64-driver.elf

$(BUILD)/finte-arm64-driver.iso: $(BUILD)/esp-arm64-driver.img tools/mkiso.py
	$(PYTHON) tools/mkiso.py --arch arm64 --efi $(BUILD)/esp-arm64-driver.img \
	  --out $@

# Architecture-labelled disk images. x86_64 keeps the hybrid BIOS/UEFI image;
# arm64 wraps the FAT16 ESP used by the ISO in an MBR.
$(BUILD)/finte-x86_64.img: $(BUILD)/finte.img
	cp $< $@

$(BUILD)/finte-arm64.img: $(BUILD)/esp-arm64.img tools/mkdiskimg.py
	$(PYTHON) tools/mkdiskimg.py --esp $(BUILD)/esp-arm64.img --out $@

$(BUILD)/finte-x86_64.iso: $(BUILD)/finte-bios.img $(BUILD)/esp-x86.iso.img \
                           tools/mkiso.py
	$(PYTHON) tools/mkiso.py --arch x86_64 --bios $(BUILD)/finte-bios.img \
	  --efi $(BUILD)/esp-x86.iso.img --out $@

$(BUILD)/finte-arm64.iso: $(BUILD)/esp-arm64.img tools/mkiso.py
	$(PYTHON) tools/mkiso.py --arch arm64 --efi $(BUILD)/esp-arm64.img \
	  --out $@

test: host
	./$(BUILD)/finte test

docs-check:
	$(PYTHON) tools/check_docs.py

selfcheck: host
	./$(BUILD)/finte selfcheck

bench: host
	./$(BUILD)/finte bench

demo: host
	./$(BUILD)/finte demo

compat: host
	./$(BUILD)/finte compat

qemu: image
	-$(QEMU) -m 256M -smp $(SMP) $(ACCEL) -drive format=raw,file=$(BUILD)/finte.img,if=ide,index=0,media=disk \
	  -boot c -display none -serial stdio -monitor none -no-reboot \
	  -device isa-debug-exit,iobase=0xf4,iosize=0x04

OVMF_CODE ?= /usr/share/OVMF/OVMF_CODE_4M.fd
OVMF_VARS ?= /usr/share/OVMF/OVMF_VARS_4M.fd
AAVMF_CODE ?= /usr/share/AAVMF/AAVMF_CODE.fd
AAVMF_VARS ?= /usr/share/AAVMF/AAVMF_VARS.fd

$(BUILD)/OVMF_VARS.fd: $(OVMF_VARS)
	cp $< $@

qemu-uefi: image $(BUILD)/OVMF_VARS.fd
	-$(QEMU) -m 256M -smp $(SMP) $(ACCEL) -machine q35 \
	  -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
	  -drive if=pflash,format=raw,file=$(BUILD)/OVMF_VARS.fd \
	  -drive format=raw,file=$(BUILD)/finte.img,if=ide,index=0,media=disk \
	  -boot c -display none -serial stdio -monitor none -no-reboot \
	  -device isa-debug-exit,iobase=0xf4,iosize=0x04

qemu-uefi-test: image $(BUILD)/OVMF_VARS.fd
	bash tools/retry.sh bash tools/qemu_uefi_test.sh

qemu-kernel: kernel-elf
	-$(QEMU) -m 256M -kernel $(BUILD)/finte.elf -display none \
	  -serial stdio -monitor none -no-reboot \
	  -device isa-debug-exit,iobase=0xf4,iosize=0x04

qemu-test: image
	bash tools/retry.sh bash tools/qemu_test.sh

$(BUILD)/disk-test.img: tools/mkdisk_test.py tools/mklfc1.py
	$(PYTHON) tools/mkdisk_test.py --out $@

$(BUILD)/swap.img:
	@mkdir -p $(BUILD)
	$(PYTHON) -c "f=open(r'$@','wb'); f.truncate(4*1024*1024); f.close()"

disk-image: $(BUILD)/disk-test.img

disk-test: host $(BUILD)/disk-test.img
	bash tools/disk_test.sh

journal-test: host
	bash tools/lfc1_journal_test.sh
	bash tools/lfc1_data_test.sh

ext4-write-test: host $(BUILD)/disk-test.img
	bash tools/ext4_write_test.sh

ntfs-write-test: host
	bash tools/ntfs_write_test.sh

qemu-ntfs-write-test: image $(BUILD)/disk-test.img
	bash tools/retry.sh bash tools/qemu_ntfs_write_test.sh

# The boot self-check has a rare scheduler timing flake under QEMU; retry a
# failed boot once. A real test assertion still fails both attempts.
net-test: image
	QEMU=$(QEMU) bash tools/qemu_net_test.sh || \
	  QEMU=$(QEMU) bash tools/qemu_net_test.sh

account-test: image
	QEMU=$(QEMU) bash tools/qemu_account_test.sh || \
	  QEMU=$(QEMU) bash tools/qemu_account_test.sh

net-iommu-test: $(BUILD)/finte-x86_64.iso
	QEMU=$(QEMU) python3 tools/net_iommu_test.py || \
	  QEMU=$(QEMU) python3 tools/net_iommu_test.py

fat-test: host
	bash tools/fat_write_test.sh

recovery-test: images
	bash tools/retry.sh bash tools/qemu_recovery_test.sh

update-test: images
	bash tools/retry.sh bash tools/qemu_update_test.sh

iommu-test: $(BUILD)/finte-x86_64.iso
	bash tools/retry.sh bash tools/qemu_iommu_test.sh

install-test: images
	bash tools/retry.sh bash tools/install_test.sh

capacity-test: host
	bash tools/lfc1_capacity_test.sh

qemu-disk-test: image $(BUILD)/disk-test.img
	bash tools/retry.sh bash tools/qemu_disk_test.sh bios

qemu-uefi-disk-test: image $(BUILD)/disk-test.img $(BUILD)/OVMF_VARS.fd
	bash tools/retry.sh bash tools/qemu_disk_test.sh uefi

qemu-uefi-disk-iommu-test: image $(BUILD)/disk-test.img $(BUILD)/OVMF_VARS.fd
	bash tools/retry.sh bash tools/qemu_disk_test.sh uefi-iommu

clean:
	rm -rf $(BUILD)
