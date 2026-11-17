# Host reference build of fargan_test (same code and weights, NPU in plain C).
#   make -C apps/fargan_test/host        -> host_decode
#   make MODEL=dir OUT=name              -> another export_model.py output
TOP   := ../../..
APP   := ..
NEUR  := $(TOP)/third_party/Codec2-mod-neural
OPUS  := $(NEUR)/third_party/opus
C2MOD := $(TOP)/third_party/Codec2-mod
MODEL ?= $(APP)/model
OUT   ?= host_decode

SRC := host_decode.c npu_host.c \
       $(APP)/fargan_nnet.c $(APP)/fargan_kernels.c $(MODEL)/fargan_npu_data.c \
       $(NEUR)/src/c2fargan.c $(NEUR)/src/c2f_features.c \
       $(OPUS)/dnn/fargan.c $(OPUS)/dnn/nnet.c $(OPUS)/dnn/parse_lpcnet_weights.c \
       $(wildcard $(C2MOD)/src/*.c)

CFLAGS := -O2 -std=gnu11 -ffp-contract=off -DSUPPRESS_PERF_WARNINGS \
          -I$(APP) -I$(NEUR)/include -I$(NEUR)/src -I$(NEUR)/model \
          -I$(OPUS) -I$(OPUS)/dnn -I$(OPUS)/celt -I$(OPUS)/include -I$(C2MOD)/inc

$(OUT): $(SRC) $(APP)/weights.S $(MODEL)/fargan_npu_weights.bin $(MODEL)/fargan_cond_weights.bin $(MODEL)/testvec.bin
	$(CC) $(CFLAGS) -o $@ $(SRC) \
	  -DFARGAN_NPU_WEIGHTS_BIN='"$(abspath $(MODEL)/fargan_npu_weights.bin)"' \
	  -DFARGAN_COND_WEIGHTS_BIN='"$(abspath $(MODEL)/fargan_cond_weights.bin)"' \
	  -DFARGAN_TESTVEC_BIN='"$(abspath $(MODEL)/testvec.bin)"' $(APP)/weights.S -lm

clean:
	rm -f $(OUT)
