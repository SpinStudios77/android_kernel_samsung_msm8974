#
# The vDSO: a small shared library that the kernel maps into every program
#

obj-vdso := vgettimeofday.o

# What is made on the way
targets := $(obj-vdso) vdso.so vdso.so.dbg vdso.lds
obj-vdso := $(addprefix $(obj)/, $(obj-vdso))

obj-y += vdso.o
extra-y += vdso.lds
CPPFLAGS_vdso.lds += -P -C -U$(ARCH)

# This code runs in programs, not in the kernel
CFLAGS_REMOVE_vgettimeofday.o = -pg -Os
CFLAGS_vgettimeofday.o = -O2 -fPIC -fno-common -fno-builtin \
	-fno-stack-protector -mthumb-interwork -DDISABLE_BRANCH_PROFILING
GCOV_PROFILE := n

VDSO_LDFLAGS := -EL -shared -nostdlib -Bsymbolic --no-undefined \
	-soname=linux-vdso.so.1 --hash-style=sysv \
	-z max-page-size=4096 -z common-page-size=4096

$(obj)/vdso.o : $(obj)/vdso.so

$(obj)/vdso.so.dbg: $(obj)/vdso.lds $(obj-vdso) FORCE
	$(call if_changed,vdsold)

$(obj)/vdso.so: $(obj)/vdso.so.dbg FORCE
	$(call if_changed,vdsostrip)

quiet_cmd_vdsold = VDSO    $@
      cmd_vdsold = $(LD) $(VDSO_LDFLAGS) -T $(filter %.lds,$^) \
		   $(filter %.o,$^) -o $@

quiet_cmd_vdsostrip = STRIP   $@
      cmd_vdsostrip = $(OBJCOPY) -S $< $@
