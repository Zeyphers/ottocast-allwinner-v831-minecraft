#ifndef H_FEATURES
#define H_FEATURES

#include <stdint.h>
#include "globals.h"

// Exact 1.21.8 (protocol 772) entity type IDs from Mojang reports/registries.json
#define E_COW_ID 28
#define E_PIG_ID 95
#define E_SHEEP_ID 106
#define E_CHICKEN_ID 25
#define E_WOLF_ID 143
#define E_ARMOR_STAND_ID 5
#define E_MINECART_ID 82
#define E_OAK_BOAT_ID 85
#define E_ENDER_DRAGON_ID 41
#define E_FISHING_BOBBER_ID 150
#define E_END_CRYSTAL_ID 43

// Exact 1.21.8 (protocol 772) mob effect IDs
#define EFF_SPEED 0
#define EFF_HASTE 2
#define EFF_STRENGTH 4
#define EFF_INSTANT_HEALTH 5
#define EFF_REGENERATION 9
#define EFF_FIRE_RESISTANCE 11
#define EFF_NIGHT_VISION 15
#define EFF_POISON 18
#define EFF_ABSORPTION 21
#define EFF_SLOW_FALLING 27

// Enchantment IDs (stored per item_uid)
#define ENCH_SHARPNESS 1
#define ENCH_EFFICIENCY 2
#define ENCH_UNBREAKING 3
#define ENCH_PROTECTION 4
#define ENCH_FORTUNE 5

// Feature init & periodic tick
void features_init(void);
void features_tick(void);

// Persistent homes & bans
void features_set_home(const char *name, int x, int y, int z, uint8_t dim);
int features_get_home(const char *name, int *x, int *y, int *z, uint8_t *dim);
int features_is_banned(const char *name);
void features_add_ban(const char *name);
int features_remove_ban(const char *name);

// Active potion effects
int features_add_effect(PlayerData *player, uint8_t effect_id, uint8_t amplifier, int duration_ticks);
void features_clear_effects(PlayerData *player);
int features_get_effect_level(PlayerData *player, uint8_t effect_id); // returns 0 if absent, else amplifier+1
int features_effect_id_from_name(const char *name);
const char *features_effect_name(uint8_t effect_id);

// Enchantments (keyed by item_uid)
void features_set_enchant(uint64_t uid, uint8_t ench_id, uint8_t level);
uint8_t features_get_enchant(uint64_t uid, uint8_t ench_id);
void features_clear_enchants(uint64_t uid);
int features_has_any_enchant(uint64_t uid);
uint8_t features_get_armor_protection_total(PlayerData *player);
uint8_t features_should_skip_durability(PlayerData *player, int slot);

// Entity / block interactions (return 1 if handled)
int features_handle_use_item(PlayerData *player, short x, short y, short z, uint8_t face, uint16_t target, uint16_t *item, uint8_t *count, uint8_t slot);
int features_handle_interact_entity(PlayerData *player, int entity_id);
int features_handle_attack_entity(PlayerData *player, int entity_id, uint8_t damage);
int features_try_totem_save(PlayerData *player);
void features_on_golden_apple(PlayerData *player);
void features_on_milk_bucket(PlayerData *player);
void features_on_player_disconnect(int client_fd);
void features_on_player_death(PlayerData *player);

// Wolf taming & breeding helpers
int features_is_wolf_tamed(int mob_index);

// Ender Dragon boss helpers
void features_dragon_spawn_if_needed(void);
void features_dragon_damage(PlayerData *attacker, int damage);
int features_dragon_is_alive(void);
int features_dragon_hp(void);
int features_end_crystals_alive(void);
const char *features_dragon_phase_name(void);
void features_dragon_reset(void);

// Extra 1.21.8 clientbound packets (exact protocol 772 IDs)
int sc_actionBar(int client_fd, const char *msg, uint16_t len);
int sc_titleText(int client_fd, const char *msg, uint16_t len);
int sc_updateMobEffect(int client_fd, int entity_id, uint8_t effect_id, uint8_t amplifier, int duration_ticks);
int sc_removeMobEffect(int client_fd, int entity_id, uint8_t effect_id);
int sc_bossBarAdd(int client_fd, const uint8_t uuid[16], const char *title, uint16_t tlen, float health, uint8_t color, uint8_t division, uint8_t flags);
int sc_bossBarHealth(int client_fd, const uint8_t uuid[16], float health);
int sc_bossBarRemove(int client_fd, const uint8_t uuid[16]);
int sc_setPassengers(int client_fd, int vehicle_eid, int passenger_eid);
int sc_disconnectPlay(int client_fd, const char *reason, uint16_t len);

#endif
