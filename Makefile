ifeq ($(strip $(DEVKITPPC)),)
$(error "Please set DEVKITPPC in your environment. export DEVKITPPC=<path to>devkitPPC")
endif

export PATH := $(DEVKITPPC)/bin:$(PATH)

include $(DEVKITPPC)/wii_rules

TARGET		:=	cursed_physx_wii
BUILD		:=	build
SOURCES		:=	.
DATA		:=	data
INCLUDES	:=	.

CXXFLAGS	:=	-g -O2 -Wall -std=gnu++17 $(MACHDEP) $(INCLUDE)
CFLAGS		:=	-g -O2 -Wall $(MACHDEP) $(INCLUDE)
LDFLAGS		:=	-g $(MACHDEP) -Wl,-Map,$(notdir $@).map
LD			:=	$(CXX)

LIBS		:=	-lfat -laesnd -lwiiuse -lbte -logc -lm
LIBPATHS	:=	-L$(DEVKITPRO)/libogc/lib/wii

ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
				$(foreach dir,$(DATA),$(CURDIR)/$(dir))
export DEPSDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
BINFILES	:=	$(foreach dir,$(DATA),$(notdir $(wildcard $(dir)/*.*)))

export OFILES	:=	$(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o) \
				$(addsuffix .o,$(BINFILES))
export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
				-I$(CURDIR)/$(BUILD) \
				-I$(DEVKITPRO)/libogc/include

.PHONY: $(BUILD) clean all

all: $(BUILD)

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).elf $(TARGET).dol

else

DEPENDS	:=	$(OFILES:.o=.d)

$(OUTPUT).dol: $(OUTPUT).elf
$(OUTPUT).elf: $(OFILES)
main.o: fluid_sfx.bin.o

%.bin.o : %.bin
	@echo $(notdir $<)
	@$(bin2o)

-include $(DEPENDS)

endif
