/*
 * Signed firmware updates (no secure boot, no eFuses): a firmware file for an update over the air ends with a 72-byte
 * trailer, "MBSG", a key id, and an ECDSA P-256 signature (r || s) of the SHA-256 of everything before the trailer.
 * firmware/tools/sign_fw.py writes it with the release key; the public key is ota_pubkey.h. The trailer lands in the
 * OTA slot after the image, where the bootloader never looks. A firmware flashed over USB needs no signature.
 */
#include "net.h"

#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "psa/crypto.h"
#include "ota_pubkey.h"

static const char *TAG = "ota_sig";

#define SIG_MAGIC "MBSG"
#define SIG_LEN   72 /* magic 4, key id 4 (little endian), r 32, s 32 */

bool web_ota_signed(const esp_partition_t *p, uint32_t len)
{
    if (!p || len <= SIG_LEN) return false;
    uint8_t tr[SIG_LEN];
    if (esp_partition_read(p, len - SIG_LEN, tr, SIG_LEN) != ESP_OK || memcmp(tr, SIG_MAGIC, 4) != 0) {
        ESP_LOGW(TAG, "no signature");
        return false;
    }
    uint32_t key_id;
    memcpy(&key_id, tr + 4, 4);
    if (key_id != OTA_KEY_ID) {
        ESP_LOGW(TAG, "signed with key %lu, this firmware knows key %lu", (unsigned long)key_id, (unsigned long)OTA_KEY_ID);
        return false;
    }
    /* SHA-256 of the image, read back from flash: what was written is what is checked */
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    uint8_t *buf = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
    bool ok = buf && psa_hash_setup(&op, PSA_ALG_SHA_256) == PSA_SUCCESS;
    const uint32_t img = len - SIG_LEN;
    for (uint32_t off = 0; ok && off < img; off += 4096) {
        uint32_t n = img - off < 4096 ? img - off : 4096;
        ok = esp_partition_read(p, off, buf, n) == ESP_OK && psa_hash_update(&op, buf, n) == PSA_SUCCESS;
    }
    free(buf);
    uint8_t h[32];
    size_t hl = 0;
    if (!ok || psa_hash_finish(&op, h, sizeof(h), &hl) != PSA_SUCCESS || hl != 32) {
        psa_hash_abort(&op);
        return false;
    }
    psa_key_attributes_t at = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&at, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&at, 256);
    psa_set_key_usage_flags(&at, PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&at, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_key_id_t key = 0;
    if (psa_import_key(&at, OTA_PUBKEY, sizeof(OTA_PUBKEY), &key) != PSA_SUCCESS) {
        ESP_LOGE(TAG, "public key import failed");
        return false;
    }
    psa_status_t st = psa_verify_hash(key, PSA_ALG_ECDSA(PSA_ALG_SHA_256), h, 32, tr + 8, 64);
    psa_destroy_key(key);
    if (st != PSA_SUCCESS) ESP_LOGW(TAG, "bad signature (%d)", (int)st);
    return st == PSA_SUCCESS;
}
