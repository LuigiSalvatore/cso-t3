# Makefile do modulo clook.
#
# Segue o mesmo padrao usado nos demais modulos de kernel do curso
# (ex.: modules/segments/Makefile do Laboratorio 3.2). Se o Makefile
# "canonico" usado pelo grupo em outro laboratorio definir
# ARCH/CROSS_COMPILE/KERNEL_DIR de forma diferente, prefira reaproveitar
# aquele e apenas copiar a linha "ccflags-y" abaixo, que e especifica
# deste modulo (necessaria para incluir o header interno elevator.h).

MODULE_NAME := clook
obj-m += $(MODULE_NAME).o

# Ajuste a versao caso o kernel gerado pelo Buildroot seja outra.
LINUX_VERSION ?= 6.12.27

# modules/clook/ -> (..) modules/ -> (..) raiz do buildroot -> output/build/linux-*
KERNEL_DIR ?= $(CURDIR)/../../output/build/linux-$(LINUX_VERSION)

# Toolchain gerada pelo Buildroot para o target qemu_x86 (ver Laboratorio 1.3).
ARCH          ?= i386
CROSS_COMPILE ?= i686-linux-

# elevator.h e um header interno do bloco de E/S do kernel (nao exportado
# para modulos out-of-tree), por isso precisa ser incluido manualmente.
ccflags-y := -I$(src)/../../output/build/linux-$(LINUX_VERSION)/block

PWD := $(CURDIR)

all:
	$(MAKE) -C $(KERNEL_DIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) M=$(PWD) modules

clean:
	$(MAKE) -C $(KERNEL_DIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) M=$(PWD) clean
