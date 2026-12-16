#ifndef SOUND_HDA_REGISTER_H
#define SOUND_HDA_REGISTER_H

// Matches linux_kernel/linux-6.18.64/include/sound/hda_register.h
#define AZX_REG_GCAP        0x00
#define   AZX_GCAP_64OK     (1U << 0)
#define   AZX_GCAP_NSDO     (3U << 1)
#define   AZX_GCAP_BSS      (31U << 3)
#define   AZX_GCAP_ISS      (15U << 8)
#define   AZX_GCAP_OSS      (15U << 12)
#define AZX_REG_VMIN        0x02
#define AZX_REG_VMAJ        0x03
#define AZX_REG_GCTL        0x08
#define   AZX_GCTL_RESET    (1U << 0)
#define   AZX_GCTL_FCNTRL   (1U << 1)
#define   AZX_GCTL_UNSOL    (1U << 8)
#define AZX_REG_WAKEEN      0x0C
#define AZX_REG_STATESTS    0x0E
#define AZX_REG_GSTS        0x10
#define AZX_REG_INTCTL      0x20
#define AZX_REG_INTSTS      0x24
#define AZX_REG_WALLCLK     0x30
#define AZX_REG_SSYNC       0x38
#define AZX_REG_CORBLBASE   0x40
#define AZX_REG_CORBUBASE   0x44
#define AZX_REG_CORBWP      0x48
#define AZX_REG_CORBRP      0x4A
#define   AZX_CORBRP_RST    (1U << 15)
#define AZX_REG_CORBCTL     0x4C
#define   AZX_CORBCTL_RUN   (1U << 1)
#define AZX_REG_CORBSTS     0x4D
#define AZX_REG_CORBSIZE    0x4E
#define AZX_REG_RIRBLBASE   0x50
#define AZX_REG_RIRBUBASE   0x54
#define AZX_REG_RIRBWP      0x58
#define   AZX_RIRBWP_RST    (1U << 15)
#define AZX_REG_RINTCNT     0x5A
#define AZX_REG_RIRBCTL     0x5C
#define   AZX_RBCTL_IRQ_EN  (1U << 0)
#define   AZX_RBCTL_DMA_EN  (1U << 1)
#define AZX_REG_RIRBSTS     0x5D
#define   AZX_RBSTS_IRQ     (1U << 0)
#define   AZX_RBSTS_OVERRUN (1U << 2)
#define AZX_REG_RIRBSIZE    0x5E
#define AZX_REG_IC          0x60
#define AZX_REG_IR          0x64
#define AZX_REG_IRS         0x68
#define   AZX_IRS_BUSY      (1U << 0)
#define   AZX_IRS_VALID     (1U << 1)
#define AZX_REG_DPLBASE     0x70
#define AZX_REG_DPUBASE     0x74
#define   AZX_DPLBASE_ENABLE 0x1U

// Stream descriptor offsets (SDn = 0x80 + n * 0x20)
#define AZX_REG_SD_CTL      0x00
#define AZX_REG_SD_STS      0x03
#define AZX_REG_SD_LPIB     0x04
#define AZX_REG_SD_CBL      0x08
#define AZX_REG_SD_LVI      0x0C
#define AZX_REG_SD_FIFOW    0x0E
#define AZX_REG_SD_FIFOSIZE 0x10
#define AZX_REG_SD_FORMAT   0x12
#define AZX_REG_SD_BDLPL    0x18
#define AZX_REG_SD_BDLPU    0x1C

#define SD_CTL_STREAM_RESET    0x01U
#define SD_CTL_DMA_START       0x02U
#define SD_CTL_TRAFFIC_PRIO    (1U << 18)
#define SD_CTL_STREAM_TAG_MASK (0xFU << 20)
#define SD_CTL_STREAM_TAG_SHIFT 20
#define SD_INT_DESC_ERR        0x10U
#define SD_INT_FIFO_ERR        0x08U
#define SD_INT_COMPLETE        0x04U
#define SD_INT_MASK            (SD_INT_DESC_ERR | SD_INT_FIFO_ERR | SD_INT_COMPLETE)

#define AZX_PCIREG_TCSEL       0x44
#define ATI_SB450_MISC_CNTR2   0x42
#define ATI_SB450_ENABLE_SNOOP 0x02
#define NVIDIA_TRANSREG        0x4E
#define NVIDIA_ISTRM_COH       0x4D
#define NVIDIA_OSTRM_COH       0x4C

// Matches linux_kernel/linux-6.18.64/include/sound/hda_verbs.h
#define AC_VERB_PARAMETERS             0x0F00U
#define AC_VERB_GET_CONNECT_LIST       0x0F02U
#define AC_VERB_GET_PIN_SENSE          0x0F09U
#define AC_VERB_GET_CONFIG_DEFAULT     0x0F1CU
#define AC_VERB_SET_STREAM_FORMAT      0x0200U
#define AC_VERB_SET_AMP_GAIN_MUTE      0x0300U
#define AC_VERB_SET_CONNECT_SEL        0x0701U
#define AC_VERB_SET_POWER_STATE        0x0705U
#define AC_VERB_SET_CHANNEL_STREAMID   0x0706U
#define AC_VERB_SET_PIN_WIDGET_CONTROL 0x0707U
#define AC_VERB_SET_EAPD_BTLENABLE     0x070CU

#define AC_PAR_VENDOR_ID        0x00U
#define AC_PAR_NODE_COUNT       0x04U
#define AC_PAR_FUNCTION_TYPE    0x05U
#define AC_PAR_AUDIO_WIDGET_CAP 0x09U
#define AC_PAR_PIN_CAP          0x0CU
#define AC_PAR_AMP_IN_CAP       0x0DU
#define AC_PAR_CONNLIST_LEN     0x0EU
#define AC_PAR_AMP_OUT_CAP      0x12U

#define AC_GRP_AUDIO_FUNCTION   0x01U

#define AC_WID_AUD_OUT          0x00U
#define AC_WID_AUD_IN           0x01U
#define AC_WID_AUD_MIX          0x02U
#define AC_WID_AUD_SEL          0x03U
#define AC_WID_PIN              0x04U
#define AC_WID_POWER            0x05U

#define AC_PINCAP_PRES_DETECT   (1U << 2)
#define AC_PINCAP_HP_DRV        (1U << 3)
#define AC_PINCAP_OUT           (1U << 4)
#define AC_PINCAP_EAPD          (1U << 16)

#define AC_PINCTL_IN_EN         (1U << 5)
#define AC_PINCTL_OUT_EN        (1U << 6)
#define AC_PINCTL_HP_EN         (1U << 7)
#define AC_EAPDBTL_EAPD         (1U << 1)

#define AC_AMP_SET_INDEX_SHIFT  8
#define AC_AMP_SET_RIGHT        (1U << 12)
#define AC_AMP_SET_LEFT         (1U << 13)
#define AC_AMP_SET_INPUT        (1U << 14)
#define AC_AMP_SET_OUTPUT       (1U << 15)

#define AC_JACK_LINE_OUT        0x0U
#define AC_JACK_SPEAKER         0x1U
#define AC_JACK_HP_OUT          0x2U
#define AC_JACK_PORT_NONE       0x1U

// Stream format 48kHz, 16-bit, 2ch: BASE=48K(0), MULT=1x(0), DIV=/1(0), BITS=16(1<<4), CHAN=2(1)
#define HDA_FMT_48K_16BIT_2CH   0x0011U

#endif // SOUND_HDA_REGISTER_H
