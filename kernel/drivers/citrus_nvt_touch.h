/* Citrus Novatek NT36672A SPI bit-bang driver (included into bsd/dev/sweet_touch.c). */
#define NVT_ENG_RST_ADDR         0x7fff80u
#define NVT_SWRST_N8_ADDR        0x03f0feu
#define NVT_SPI_RD_FAST_ADDR     0x03f310u
#define NVT_TRIMID_ADDR          0x01f64eu
#define NVT_EVENT_BUF_ADDR       0x021c00u
#define NVT_BOOT_RDY_ADDR        0x03f10du
#define NVT_ILM_LENGTH_ADDR      0x03f118u
#define NVT_DLM_LENGTH_ADDR      0x03f130u
#define NVT_ILM_DES_ADDR         0x03f128u
#define NVT_DLM_DES_ADDR         0x03f12cu
#define NVT_G_ILM_CHECKSUM_ADDR  0x03f100u
#define NVT_G_DLM_CHECKSUM_ADDR  0x03f104u
#define NVT_BLD_CRC_EN_ADDR      0x03f30eu
#define NVT_EVENT_HOST_CMD       0x50u
#define NVT_EVENT_RESET_COMPLETE 0x60u

static unsigned nvt_mosi = CITRUS9_MOSI;
static unsigned nvt_miso = CITRUS9_MISO;
static bool nvt_use_geni = false;
static vm_offset_t nvt_se = 0;

static uint8_t
nvt_bb_byte(vm_offset_t west, uint8_t value)
{
	uint8_t rx = 0;
	int bit;

	for (bit = 7; bit >= 0; bit--) {
		touch_wr(west, CITRUS_GPIO_IO(nvt_mosi),
		    (value >> bit) & 1u ? 2u : 0u);
		delay(1);
		touch_wr(west, CITRUS_GPIO_IO(CITRUS8_BB_CLK), 2u);
		rx = (uint8_t)((rx << 1) |
		    (touch_rd(west, CITRUS_GPIO_IO(nvt_miso)) & 1u));
		delay(1);
		touch_wr(west, CITRUS_GPIO_IO(CITRUS8_BB_CLK), 0u);
		delay(1);
	}
	return rx;
}

static uint32_t
nvt_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void
nvt_spi_write(vm_offset_t west, const uint8_t *buf, unsigned len)
{
	unsigned i;

	if (!len) {
		return;
	}
	if (nvt_use_geni && nvt_se) {
		uint8_t tx[64], rx[64];
		if (len <= sizeof(tx)) {
			tx[0] = (uint8_t)(buf[0] | 0x80u);
			memcpy(tx + 1, buf + 1, len - 1u);
			(void)citrus_spi_cmd(nvt_se, tx, rx, len, false);
		}
		return;
	}
	citrus8_bb_set(west, CITRUS8_BB_CS, true, false);
	delay(25);
	(void)nvt_bb_byte(west, (uint8_t)(buf[0] | 0x80u));
	for (i = 1; i < len; i++) {
		(void)nvt_bb_byte(west, buf[i]);
	}
	delay(2);
	citrus8_bb_set(west, CITRUS8_BB_CS, true, true);
	delay(5);
}

static void
nvt_spi_read(vm_offset_t west, uint8_t addr7, uint8_t *out, unsigned len)
{
	unsigned i;

	if (nvt_use_geni && nvt_se) {
		uint8_t tx[64], rx[64];
		if (len + 2u <= sizeof(tx)) {
			memset(tx, 0, len + 2u);
			memset(rx, 0, len + 2u);
			tx[0] = (uint8_t)(addr7 & 0x7fu);
			if (citrus_spi_cmd(nvt_se, tx, rx, len + 2u, false)) {
				memcpy(out, rx + 2, len);
			} else {
				memset(out, 0xff, len);
			}
		}
		return;
	}
	citrus8_bb_set(west, CITRUS8_BB_CS, true, false);
	delay(25);
	(void)nvt_bb_byte(west, (uint8_t)(addr7 & 0x7fu));
	(void)nvt_bb_byte(west, 0x00u);
	for (i = 0; i < len; i++) {
		out[i] = nvt_bb_byte(west, 0x00u);
	}
	delay(2);
	citrus8_bb_set(west, CITRUS8_BB_CS, true, true);
	delay(5);
}

static void
nvt_set_page(vm_offset_t west, uint32_t addr)
{
	uint8_t b[3] = {
		0xffu,
		(uint8_t)((addr >> 15) & 0xffu),
		(uint8_t)((addr >> 7) & 0xffu),
	};
	nvt_spi_write(west, b, 3);
}

static void
nvt_write_addr(vm_offset_t west, uint32_t addr, uint8_t val)
{
	uint8_t b[2] = {(uint8_t)(addr & 0x7fu), val};

	nvt_set_page(west, addr);
	nvt_spi_write(west, b, 2);
}

static void
nvt_eng_reset(vm_offset_t west)
{
	nvt_write_addr(west, NVT_ENG_RST_ADDR, 0x5au);
	touch_wait(2);
}

static void
nvt_bootloader_reset(vm_offset_t west)
{
	nvt_write_addr(west, NVT_SWRST_N8_ADDR, 0x69u);
	touch_wait(5);
	nvt_write_addr(west, NVT_SPI_RD_FAST_ADDR, 0x00u);
}

static void
nvt_write_sram(vm_offset_t west, uint32_t sram_addr, uint32_t size, uint32_t bin_addr)
{
	static uint8_t chunk[513];

	unsigned max_chunk = nvt_use_geni ? 48u : 512u;

	while (size > 0) {
		unsigned n = size > max_chunk ? max_chunk : size;
		nvt_set_page(west, sram_addr);
		chunk[0] = (uint8_t)(sram_addr & 0x7fu);
		memcpy(chunk + 1, citrus_nvt_fw + bin_addr, n);
		nvt_spi_write(west, chunk, n + 1u);
		sram_addr += n;
		bin_addr += n;
		size -= n;
	}
}

static void
nvt_set_bld_crc_bank(vm_offset_t west, uint32_t des_addr, uint32_t sram_addr,
    uint32_t len_addr, uint32_t size, uint32_t g_crc_addr, uint32_t crc)
{
	uint8_t b[5];

	nvt_set_page(west, des_addr);
	b[0] = (uint8_t)(des_addr & 0x7fu);
	b[1] = (uint8_t)(sram_addr & 0xffu);
	b[2] = (uint8_t)((sram_addr >> 8) & 0xffu);
	b[3] = (uint8_t)((sram_addr >> 16) & 0xffu);
	nvt_spi_write(west, b, 4);

	b[0] = (uint8_t)(len_addr & 0x7fu);
	b[1] = (uint8_t)(size & 0xffu);
	b[2] = (uint8_t)((size >> 8) & 0xffu);
	nvt_spi_write(west, b, 3);

	b[0] = (uint8_t)(g_crc_addr & 0x7fu);
	b[1] = (uint8_t)(crc & 0xffu);
	b[2] = (uint8_t)((crc >> 8) & 0xffu);
	b[3] = (uint8_t)((crc >> 16) & 0xffu);
	b[4] = (uint8_t)((crc >> 24) & 0xffu);
	nvt_spi_write(west, b, 5);
}

static bool
citrus_nvt_bringup(void)
{
	vm_offset_t west, south;
	uint8_t id[6] = {0}, b[2], reset_state = 0;
	uint32_t end, info_sec_num, ovly_info, ovly_sec_num, partition, list;
	uint32_t ilm_sram = 0, ilm_size = 0, ilm_crc = 0;
	uint32_t dlm_sram = 0, dlm_size = 0, dlm_crc = 0;
	unsigned retry, i;

	west = ml_io_map(CITRUS_WEST_PA, 0x80000);
	south = ml_io_map(CITRUS_SOUTH_PA, 0x80000);
	if (!west || !south) {
		printf("CITRUS NVT: GPIO mapping failed\n");
		return false;
	}
	nvt_use_geni = false;
	citrus8_bb_set(west, CITRUS8_BB_CLK, true, false);
	citrus8_bb_set(west, CITRUS8_BB_CS, true, true);
	citrus_gpio(west, CITRUS_PIN_IRQ, 0, 0, 8, false, false);
	citrus_gpio(south, CITRUS_PIN_RESET, 0, 3, 3, true, false);
	touch_wait(2);

	for (i = 0; i < 2; i++) {
		nvt_mosi = (i == 0) ? CITRUS9_MOSI : CITRUS9_MISO;
		nvt_miso = (i == 0) ? CITRUS9_MISO : CITRUS9_MOSI;
		citrus8_bb_set(west, nvt_mosi, true, false);
		citrus_gpio(west, nvt_miso, 0, 1, 3, false, false);
		citrus_gpio(south, CITRUS_PIN_RESET, 0, 3, 3, true, false);
		touch_wait(2);
		if (i == 0) {
			printf("CITRUS NVT: pins rst=%#x cs=%#x clk=%#x mosi=%#x miso=%#x\n",
			    touch_rd(south, CITRUS_GPIO_IO(CITRUS_PIN_RESET)),
			    touch_rd(west, CITRUS_GPIO_IO(CITRUS8_BB_CS)),
			    touch_rd(west, CITRUS_GPIO_IO(CITRUS8_BB_CLK)),
			    touch_rd(west, CITRUS_GPIO_IO(nvt_mosi)),
			    touch_rd(west, CITRUS_GPIO_IO(nvt_miso)));
		}
		nvt_eng_reset(west);
		citrus_gpio(south, CITRUS_PIN_RESET, 0, 3, 3, true, true);
		touch_wait(15);
		nvt_bootloader_reset(west);
		nvt_set_page(west, NVT_TRIMID_ADDR);
		nvt_spi_read(west, (uint8_t)(NVT_TRIMID_ADDR & 0x7fu), id, 6);
		printf("CITRUS NVT: bb mosi=%u miso=%u trim id %02x %02x %02x %02x %02x %02x irq93=%#x\n",
		    nvt_mosi, nvt_miso, id[0], id[1], id[2], id[3], id[4], id[5],
		    touch_rd(west, CITRUS_GPIO_IO(CITRUS_PIN_IRQ)) & 1u);
		if (id[3] == 0x72u && id[4] == 0x66u && id[5] == 0x03u) {
			break;
		}
	}
	if (id[3] != 0x72u || id[4] != 0x66u || id[5] != 0x03u) {
		nvt_se = ml_io_map(0x04a88000u, 0x4000);
		if (nvt_se) {
			citrus_gpio(west, CITRUS_PIN_MOSI, 1, 1, 3, false, false);
			citrus_gpio(west, CITRUS_PIN_MISO, 1, 1, 3, false, false);
			citrus_gpio(west, CITRUS_PIN_CLK,  1, 1, 3, false, false);
			citrus_gpio(west, CITRUS_PIN_CS0,  1, 3, 3, false, false);
			citrus7_se_init(nvt_se);
			citrus_touch_se_recover(nvt_se);
			touch_wr(nvt_se, SE_SPI_DELAYS, 200u);
			nvt_use_geni = true;
			for (i = 0; i < 2; i++) {
				touch_wr(nvt_se, SE_SPI_DEMUX_SEL, i);
				citrus_gpio(south, CITRUS_PIN_RESET, 0, 3, 3, true, false);
				touch_wait(2);
				nvt_eng_reset(west);
				citrus_gpio(south, CITRUS_PIN_RESET, 0, 3, 3, true, true);
				touch_wait(15);
				nvt_bootloader_reset(west);
				nvt_set_page(west, NVT_TRIMID_ADDR);
				nvt_spi_read(west, (uint8_t)(NVT_TRIMID_ADDR & 0x7fu), id, 6);
				printf("CITRUS NVT: geni demux=%u trim id %02x %02x %02x %02x %02x %02x\n",
				    i, id[0], id[1], id[2], id[3], id[4], id[5]);
				if (id[3] == 0x72u && id[4] == 0x66u && id[5] == 0x03u) {
					break;
				}
			}
		}
	}
	if (id[3] != 0x72u || id[4] != 0x66u || id[5] != 0x03u) {
		printf("CITRUS NVT: unexpected chip trim id\n");
		return false;
	}

	end = nvt_le32(citrus_nvt_fw);
	if (end < 0x30u || end > citrus_nvt_fw_len) {
		printf("CITRUS NVT: bad fw header end=%#x\n", end);
		return false;
	}
	info_sec_num = (end - 0x30u) / 0x10u;
	ovly_info = (citrus_nvt_fw[0x28] >> 4) & 1u;
	ovly_sec_num = ovly_info ? (citrus_nvt_fw[0x28] & 0x0fu) : 0u;
	partition = 2u + ovly_sec_num + info_sec_num;

	for (retry = 0; retry < 3; retry++) {
		nvt_bootloader_reset(west);
		for (list = 0; list < partition; list++) {
			uint32_t bin_addr, sram_addr, size;
			if (list < 2u) {
				bin_addr = nvt_le32(citrus_nvt_fw + list * 12u);
				sram_addr = nvt_le32(citrus_nvt_fw + 4u + list * 12u);
				size = nvt_le32(citrus_nvt_fw + 8u + list * 12u);
				if (list == 0u) {
					ilm_sram = sram_addr;
					ilm_size = size;
					ilm_crc = nvt_le32(citrus_nvt_fw + 0x18u);
				} else {
					dlm_sram = sram_addr;
					dlm_size = size;
					dlm_crc = nvt_le32(citrus_nvt_fw + 0x1cu);
				}
			} else if (list < 2u + info_sec_num) {
				uint32_t pos = 0x30u + 0x10u * (list - 2u);
				sram_addr = nvt_le32(citrus_nvt_fw + pos);
				size = nvt_le32(citrus_nvt_fw + pos + 4u);
				bin_addr = nvt_le32(citrus_nvt_fw + pos + 8u);
			} else {
				continue;
			}
			if (size == 0u || bin_addr + size >= citrus_nvt_fw_len) {
				continue;
			}
			nvt_write_sram(west, sram_addr, size + 1u, bin_addr);
		}
		nvt_set_bld_crc_bank(west, NVT_ILM_DES_ADDR, ilm_sram,
		    NVT_ILM_LENGTH_ADDR, ilm_size, NVT_G_ILM_CHECKSUM_ADDR, ilm_crc);
		nvt_set_bld_crc_bank(west, NVT_DLM_DES_ADDR, dlm_sram,
		    NVT_DLM_LENGTH_ADDR, dlm_size, NVT_G_DLM_CHECKSUM_ADDR, dlm_crc);

		nvt_set_page(west, NVT_BLD_CRC_EN_ADDR);
		nvt_spi_read(west, (uint8_t)(NVT_BLD_CRC_EN_ADDR & 0x7fu), b, 1);
		b[1] = (uint8_t)(b[0] | 0x80u);
		b[0] = (uint8_t)(NVT_BLD_CRC_EN_ADDR & 0x7fu);
		nvt_spi_write(west, b, 2);

		nvt_set_page(west, NVT_EVENT_BUF_ADDR);
		b[0] = NVT_EVENT_RESET_COMPLETE;
		b[1] = 0x00u;
		nvt_spi_write(west, b, 2);
		b[0] = NVT_EVENT_HOST_CMD;
		b[1] = 0xaeu;
		nvt_spi_write(west, b, 2);

		nvt_write_addr(west, NVT_BOOT_RDY_ADDR, 0x01u);
		touch_wait(5);

		nvt_set_page(west, NVT_EVENT_BUF_ADDR);
		for (i = 0; i < 20; i++) {
			nvt_spi_read(west, NVT_EVENT_RESET_COMPLETE, &reset_state, 1);
			if (reset_state >= 0xa0u && reset_state <= 0xafu) {
				printf("CITRUS NVT: fw booted reset_state=%#x (retry=%u)\n",
				    reset_state, retry);
				return true;
			}
			touch_wait(10);
		}
		printf("CITRUS NVT: reset_state=%#x retry=%u\n", reset_state, retry);
	}
	printf("CITRUS NVT: fw boot failed\n");
	return false;
}

static void
citrus_nvt_report_loop(void)
{
	vm_offset_t west;
	static uint8_t rep[68];
	bool down[10] = {false};
	int lx[10] = {0}, ly[10] = {0};
	unsigned cycle, i, shown = 0;

	west = ml_io_map(CITRUS_WEST_PA, 0x80000);
	if (!west) {
		return;
	}
	nvt_set_page(west, NVT_EVENT_BUF_ADDR);
	printf("CITRUS NVT: reporting touch events\n");
	for (cycle = 0; ; cycle++) {
		bool irq_low = (touch_rd(west, CITRUS_GPIO_IO(CITRUS_PIN_IRQ)) & 1u) == 0;
		if (irq_low || (cycle % 100u) == 0u) {
			bool seen[10] = {false};
			nvt_spi_read(west, 0x00u, rep, nvt_use_geni ? 60u : 65u);
			if (rep[0] != 0xffu) {
				if (shown < 4 && (rep[0] & 0x07u) != 0u) {
					printf("CITRUS NVT: raw %02x %02x %02x %02x %02x %02x\n",
					    rep[0], rep[1], rep[2], rep[3], rep[4], rep[5]);
					shown++;
				}
				for (i = 0; i < 10u; i++) {
					unsigned pos = i * 6u;
					unsigned id = rep[pos] >> 3;
					unsigned ev = rep[pos] & 0x07u;
					if (id >= 1u && id <= 10u && (ev == 1u || ev == 2u)) {
						unsigned idx = id - 1u;
						int x = (int)(((uint32_t)rep[pos + 1] << 4) |
						    ((uint32_t)rep[pos + 3] >> 4));
						int y = (int)(((uint32_t)rep[pos + 2] << 4) |
						    ((uint32_t)rep[pos + 3] & 0x0fu));
						seen[idx] = true;
						lx[idx] = x;
						ly[idx] = y;
						if (!down[idx]) {
							down[idx] = true;
							printf("CITRUS NVT: down id=%u %d,%d\n", idx, x, y);
						}
						sweet_hid_touch((int)idx, 1, x, y);
					}
				}
				for (i = 0; i < 10u; i++) {
					if (down[i] && !seen[i]) {
						down[i] = false;
						printf("CITRUS NVT: up id=%u %d,%d\n", i, lx[i], ly[i]);
						sweet_hid_touch((int)i, 0, lx[i], ly[i]);
					}
				}
			}
		}
		touch_wait(2);
	}
}

