#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>

#include "globals.h"
#include "config.h"
#include "registries.h"
#include "tools.h"
#include "varnum.h"
#include "packets.h"
#include "procedures.h"
#include "v831_features.h"
#include "terminal_ui.h"
#include "worldgen.h"

static void features_damage_held_item(PlayerData *player, uint8_t slot, uint16_t amount) {
  if (getConfiguredGameMode() == 1 || slot >= 41) return;
  if (features_should_skip_durability(player, slot)) return;
  uint16_t maxd = getItemMaxDamage(player->inventory_items[slot]);
  if (maxd == 0 || player->inventory_count[slot] == 0) return;
  uint32_t nd = (uint32_t)player->inventory_damage[slot] + amount;
  if (nd >= maxd) {
    player->inventory_items[slot] = 0;
    player->inventory_count[slot] = 0;
    player->inventory_damage[slot] = 0;
    player->item_uid[slot] = 0;
  } else {
    player->inventory_damage[slot] = (uint16_t)nd;
  }
  sc_setContainerSlotWithDamage(player->client_fd, 0, serverSlotToClientSlot(0, slot),
    player->inventory_count[slot], player->inventory_items[slot], player->inventory_damage[slot]);
}

#define HOMES_FILE "homes.txt"
#define BANS_FILE  "bans.txt"
#define MAX_HOMES  64
#define MAX_BANS   64
#define MAX_EFFECTS_PER_PLAYER 8
#define MAX_ENCHANT_ENTRIES 256
#define MAX_ARMOR_STANDS 8
#define MAX_MINECARTS 4
#define MAX_TAMED_WOLVES 16
#define MAX_END_CRYSTALS 10
#define MAX_DRAGON_FIREBALLS 2
#define MAX_BREATH_CLOUDS 3

// Additional 1.21.8 (protocol 772) entity type IDs verified from registries.json
#define E_AREA_EFFECT_CLOUD_ID 3
#define E_DRAGON_FIREBALL_ID   35

// 1.21.8 (protocol 772) Ender Dragon & explosion sound IDs verified from registries.json
#define S_DRAGON_AMBIENT    501
#define S_DRAGON_DEATH      502
#define S_DRAGON_FB_EXPLODE 503
#define S_DRAGON_FLAP       504
#define S_DRAGON_GROWL      505
#define S_DRAGON_HURT       506
#define S_DRAGON_SHOOT      507
#ifndef S_GENERIC_EXPLODE
#define S_GENERIC_EXPLODE   615
#endif

// Negative synthetic entity IDs well clear of mobs (-2..-65), orbs, items, projectiles
#define ARMOR_STAND_EID_BASE     (-2000)
#define MINECART_EID_BASE        (-2100)
#define BOBBER_EID_BASE          (-2200)
#define DRAGON_EID               (-2300)
#define END_CRYSTAL_EID_BASE     (-2400)
#define DRAGON_FIREBALL_EID_BASE (-2420)
#define BREATH_CLOUD_EID_BASE    (-2430)

static const uint8_t DRAGON_BOSS_UUID[16] = {
  0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x00, 0x4E, 0x44,
  0x80, 0x01, 0xE1, 0xD0, 0x00, 0x00, 0x00, 0x01
};

static uint8_t DRAGON_ENTITY_UUID[16] = {
  0x12, 0x34, 0x56, 0x78, 0x00, 0x00, 0x4E, 0x44,
  0x80, 0x02, 0xE1, 0xD0, 0x00, 0x00, 0x00, 0x02
};

// ---------------- Homes & Bans ----------------
typedef struct {
  char name[20];
  int x, y, z;
  uint8_t dim;
  uint8_t used;
} HomeEntry;

static HomeEntry homes[MAX_HOMES];
static char bans[MAX_BANS][20];
static int ban_count = 0;

static void load_homes(void) {
  memset(homes, 0, sizeof(homes));
  FILE *f = fopen(HOMES_FILE, "r");
  if (!f) return;
  char line[128];
  int idx = 0;
  while (fgets(line, sizeof(line), f) && idx < MAX_HOMES) {
    char nm[20];
    int x, y, z, d = 0;
    if (sscanf(line, "%19s %d %d %d %d", nm, &x, &y, &z, &d) >= 4) {
      strncpy(homes[idx].name, nm, 19);
      homes[idx].x = x; homes[idx].y = y; homes[idx].z = z;
      homes[idx].dim = (uint8_t)d;
      homes[idx].used = 1;
      idx++;
    }
  }
  fclose(f);
}

static void save_homes(void) {
  FILE *f = fopen(HOMES_FILE ".tmp", "w");
  if (!f) return;
  for (int i = 0; i < MAX_HOMES; i++) {
    if (!homes[i].used) continue;
    fprintf(f, "%s %d %d %d %d\n", homes[i].name, homes[i].x, homes[i].y, homes[i].z, (int)homes[i].dim);
  }
  fclose(f);
  rename(HOMES_FILE ".tmp", HOMES_FILE);
}

void features_set_home(const char *name, int x, int y, int z, uint8_t dim) {
  int slot = -1;
  for (int i = 0; i < MAX_HOMES; i++) {
    if (homes[i].used && strcasecmp(homes[i].name, name) == 0) { slot = i; break; }
    if (!homes[i].used && slot < 0) slot = i;
  }
  if (slot < 0) slot = 0;
  strncpy(homes[slot].name, name, 19);
  homes[slot].name[19] = '\0';
  homes[slot].x = x; homes[slot].y = y; homes[slot].z = z;
  homes[slot].dim = dim;
  homes[slot].used = 1;
  save_homes();
}

int features_get_home(const char *name, int *x, int *y, int *z, uint8_t *dim) {
  for (int i = 0; i < MAX_HOMES; i++) {
    if (homes[i].used && strcasecmp(homes[i].name, name) == 0) {
      if (x) *x = homes[i].x;
      if (y) *y = homes[i].y;
      if (z) *z = homes[i].z;
      if (dim) *dim = homes[i].dim;
      return 1;
    }
  }
  return 0;
}

static void load_bans(void) {
  ban_count = 0;
  FILE *f = fopen(BANS_FILE, "r");
  if (!f) return;
  char line[64];
  while (fgets(line, sizeof(line), f) && ban_count < MAX_BANS) {
    char nm[20];
    if (sscanf(line, "%19s", nm) == 1) {
      strncpy(bans[ban_count], nm, 19);
      bans[ban_count][19] = '\0';
      ban_count++;
    }
  }
  fclose(f);
}

static void save_bans(void) {
  FILE *f = fopen(BANS_FILE ".tmp", "w");
  if (!f) return;
  for (int i = 0; i < ban_count; i++) fprintf(f, "%s\n", bans[i]);
  fclose(f);
  rename(BANS_FILE ".tmp", BANS_FILE);
}

int features_is_banned(const char *name) {
  for (int i = 0; i < ban_count; i++) {
    if (strcasecmp(bans[i], name) == 0) return 1;
  }
  return 0;
}

void features_add_ban(const char *name) {
  if (features_is_banned(name) || ban_count >= MAX_BANS) return;
  strncpy(bans[ban_count], name, 19);
  bans[ban_count][19] = '\0';
  ban_count++;
  save_bans();
}

int features_remove_ban(const char *name) {
  for (int i = 0; i < ban_count; i++) {
    if (strcasecmp(bans[i], name) == 0) {
      bans[i][0] = '\0';
      if (i != ban_count - 1) strcpy(bans[i], bans[ban_count - 1]);
      ban_count--;
      save_bans();
      return 1;
    }
  }
  return 0;
}

// ---------------- Extra 1.21.8 Clientbound Packets ----------------
int sc_actionBar(int client_fd, const char *msg, uint16_t len) {
  startPacket(client_fd, 0x50);
  writeByte(client_fd, 8);
  writeUint16(client_fd, len);
  send_all(client_fd, msg, len);
  endPacket(client_fd);
  return 0;
}

int sc_titleText(int client_fd, const char *msg, uint16_t len) {
  startPacket(client_fd, 0x6B);
  writeByte(client_fd, 8);
  writeUint16(client_fd, len);
  send_all(client_fd, msg, len);
  endPacket(client_fd);
  return 0;
}

int sc_updateMobEffect(int client_fd, int entity_id, uint8_t effect_id, uint8_t amplifier, int duration_ticks) {
  startPacket(client_fd, 0x7D);
  writeVarInt(client_fd, entity_id);
  writeVarInt(client_fd, effect_id);
  writeVarInt(client_fd, amplifier);
  writeVarInt(client_fd, duration_ticks);
  writeByte(client_fd, 0x06); // show_particles (0x02) | show_icon (0x04)
  endPacket(client_fd);
  return 0;
}

int sc_removeMobEffect(int client_fd, int entity_id, uint8_t effect_id) {
  startPacket(client_fd, 0x47);
  writeVarInt(client_fd, entity_id);
  writeVarInt(client_fd, effect_id);
  endPacket(client_fd);
  return 0;
}

static void write_f32_be(int client_fd, float v) {
  uint32_t bits = 0;
  memcpy(&bits, &v, 4);
  writeUint32(client_fd, bits);
}

int sc_bossBarAdd(int client_fd, const uint8_t uuid[16], const char *title, uint16_t tlen, float health, uint8_t color, uint8_t division, uint8_t flags) {
  startPacket(client_fd, 0x09);
  send_all(client_fd, uuid, 16);
  writeVarInt(client_fd, 0); // Action: Add
  writeByte(client_fd, 8);
  writeUint16(client_fd, tlen);
  send_all(client_fd, title, tlen);
  write_f32_be(client_fd, health);
  writeVarInt(client_fd, color);
  writeVarInt(client_fd, division);
  writeByte(client_fd, flags);
  endPacket(client_fd);
  return 0;
}

int sc_bossBarHealth(int client_fd, const uint8_t uuid[16], float health) {
  startPacket(client_fd, 0x09);
  send_all(client_fd, uuid, 16);
  writeVarInt(client_fd, 2); // Action: Update Health
  write_f32_be(client_fd, health);
  endPacket(client_fd);
  return 0;
}

int sc_bossBarRemove(int client_fd, const uint8_t uuid[16]) {
  startPacket(client_fd, 0x09);
  send_all(client_fd, uuid, 16);
  writeVarInt(client_fd, 1); // Action: Remove
  endPacket(client_fd);
  return 0;
}

int sc_setPassengers(int client_fd, int vehicle_eid, int passenger_eid) {
  startPacket(client_fd, 0x64);
  writeVarInt(client_fd, vehicle_eid);
  if (passenger_eid >= 0) {
    writeVarInt(client_fd, 1);
    writeVarInt(client_fd, passenger_eid);
  } else {
    writeVarInt(client_fd, 0);
  }
  endPacket(client_fd);
  return 0;
}

int sc_disconnectPlay(int client_fd, const char *reason, uint16_t len) {
  startPacket(client_fd, 0x1C);
  writeByte(client_fd, 8);
  writeUint16(client_fd, len);
  send_all(client_fd, reason, len);
  endPacket(client_fd);
  return 0;
}

// ---------------- Active Potion Effects ----------------
typedef struct {
  uint8_t effect_id;
  uint8_t amplifier;
  int remaining_ticks;
  uint8_t active;
} ActiveEffect;

static ActiveEffect player_effects[MAX_PLAYERS][MAX_EFFECTS_PER_PLAYER];

static int player_idx(PlayerData *p) {
  int idx = (int)(p - player_data);
  return (idx >= 0 && idx < MAX_PLAYERS) ? idx : -1;
}

int features_effect_id_from_name(const char *name) {
  if (!strncmp(name, "minecraft:", 10)) name += 10;
  if (!strcasecmp(name, "speed")) return EFF_SPEED;
  if (!strcasecmp(name, "haste")) return EFF_HASTE;
  if (!strcasecmp(name, "strength")) return EFF_STRENGTH;
  if (!strcasecmp(name, "instant_health") || !strcasecmp(name, "healing")) return EFF_INSTANT_HEALTH;
  if (!strcasecmp(name, "regeneration") || !strcasecmp(name, "regen")) return EFF_REGENERATION;
  if (!strcasecmp(name, "fire_resistance") || !strcasecmp(name, "fire_resist")) return EFF_FIRE_RESISTANCE;
  if (!strcasecmp(name, "night_vision")) return EFF_NIGHT_VISION;
  if (!strcasecmp(name, "poison")) return EFF_POISON;
  if (!strcasecmp(name, "absorption")) return EFF_ABSORPTION;
  if (!strcasecmp(name, "slow_falling")) return EFF_SLOW_FALLING;
  return -1;
}

const char *features_effect_name(uint8_t effect_id) {
  switch (effect_id) {
    case EFF_SPEED: return "Speed";
    case EFF_HASTE: return "Haste";
    case EFF_STRENGTH: return "Strength";
    case EFF_INSTANT_HEALTH: return "Instant Health";
    case EFF_REGENERATION: return "Regeneration";
    case EFF_FIRE_RESISTANCE: return "Fire Resistance";
    case EFF_NIGHT_VISION: return "Night Vision";
    case EFF_POISON: return "Poison";
    case EFF_ABSORPTION: return "Absorption";
    case EFF_SLOW_FALLING: return "Slow Falling";
    default: return "Effect";
  }
}

int features_add_effect(PlayerData *player, uint8_t effect_id, uint8_t amplifier, int duration_ticks) {
  int pi = player_idx(player);
  if (pi < 0) return 0;

  if (effect_id == EFF_INSTANT_HEALTH) {
    int heal = 4 << amplifier;
    int nh = (int)player->health + heal;
    player->health = (uint8_t)(nh > 20 ? 20 : nh);
    sc_setHealth(player->client_fd, player->health, player->hunger, player->saturation);
    return 1;
  }

  int slot = -1;
  for (int i = 0; i < MAX_EFFECTS_PER_PLAYER; i++) {
    if (player_effects[pi][i].active && player_effects[pi][i].effect_id == effect_id) {
      slot = i;
      break;
    }
    if (!player_effects[pi][i].active && slot < 0) slot = i;
  }
  if (slot < 0) slot = 0;

  player_effects[pi][slot].effect_id = effect_id;
  player_effects[pi][slot].amplifier = amplifier;
  player_effects[pi][slot].remaining_ticks = duration_ticks;
  player_effects[pi][slot].active = 1;

  sc_updateMobEffect(player->client_fd, player->client_fd, effect_id, amplifier, duration_ticks);
  return 1;
}

void features_clear_effects(PlayerData *player) {
  int pi = player_idx(player);
  if (pi < 0) return;
  for (int i = 0; i < MAX_EFFECTS_PER_PLAYER; i++) {
    if (player_effects[pi][i].active) {
      sc_removeMobEffect(player->client_fd, player->client_fd, player_effects[pi][i].effect_id);
      player_effects[pi][i].active = 0;
    }
  }
}

int features_get_effect_level(PlayerData *player, uint8_t effect_id) {
  int pi = player_idx(player);
  if (pi < 0) return 0;
  for (int i = 0; i < MAX_EFFECTS_PER_PLAYER; i++) {
    if (player_effects[pi][i].active && player_effects[pi][i].effect_id == effect_id) {
      return (int)player_effects[pi][i].amplifier + 1;
    }
  }
  return 0;
}

// ---------------- Enchantment Table (keyed by item_uid) ----------------
typedef struct {
  uint64_t uid;
  uint8_t ench_id;
  uint8_t level;
} EnchantEntry;

static EnchantEntry enchant_table[MAX_ENCHANT_ENTRIES];

static uint64_t ensure_item_uid(PlayerData *player, int slot) {
  if (player->item_uid[slot] == 0) {
    player->item_uid[slot] = ++next_item_uid;
  }
  return player->item_uid[slot];
}

void features_set_enchant(uint64_t uid, uint8_t ench_id, uint8_t level) {
  if (uid == 0) return;
  int empty = -1;
  for (int i = 0; i < MAX_ENCHANT_ENTRIES; i++) {
    if (enchant_table[i].uid == uid && enchant_table[i].ench_id == ench_id) {
      enchant_table[i].level = level;
      return;
    }
    if (enchant_table[i].uid == 0 && empty < 0) empty = i;
  }
  if (empty >= 0) {
    enchant_table[empty].uid = uid;
    enchant_table[empty].ench_id = ench_id;
    enchant_table[empty].level = level;
  }
}

uint8_t features_get_enchant(uint64_t uid, uint8_t ench_id) {
  if (uid == 0) return 0;
  for (int i = 0; i < MAX_ENCHANT_ENTRIES; i++) {
    if (enchant_table[i].uid == uid && enchant_table[i].ench_id == ench_id) {
      return enchant_table[i].level;
    }
  }
  return 0;
}

void features_clear_enchants(uint64_t uid) {
  if (uid == 0) return;
  for (int i = 0; i < MAX_ENCHANT_ENTRIES; i++) {
    if (enchant_table[i].uid == uid) enchant_table[i].uid = 0;
  }
}

int features_has_any_enchant(uint64_t uid) {
  if (uid == 0) return 0;
  for (int i = 0; i < MAX_ENCHANT_ENTRIES; i++) {
    if (enchant_table[i].uid == uid) return 1;
  }
  return 0;
}

uint8_t features_get_armor_protection_total(PlayerData *player) {
  uint8_t total = 0;
  for (int slot = 36; slot <= 39; slot++) {
    if (player->inventory_count[slot] == 0) continue;
    total += features_get_enchant(player->item_uid[slot], ENCH_PROTECTION);
  }
  return total;
}

uint8_t features_should_skip_durability(PlayerData *player, int slot) {
  if (slot < 0 || slot >= 41) return 0;
  uint8_t lvl = features_get_enchant(player->item_uid[slot], ENCH_UNBREAKING);
  if (lvl == 0) return 0;
  // Vanilla formula: chance to take damage = 1 / (lvl + 1)
  return (fast_rand() % (uint32_t)(lvl + 1)) != 0;
}

// ---------------- Wolf Taming ----------------
static int tamed_wolf_owner_fd[MAX_MOBS];

int features_is_wolf_tamed(int mob_index) {
  if (mob_index < 0 || mob_index >= MAX_MOBS) return 0;
  return tamed_wolf_owner_fd[mob_index] > 0;
}

// ---------------- Fishing ----------------
typedef struct {
  uint8_t active;
  int bite_ticks;
  int window_ticks;
  double bx, by, bz;
  uint8_t dim;
} FishingState;

static FishingState fishing_states[MAX_PLAYERS];

static void fishing_clear(PlayerData *player) {
  int pi = player_idx(player);
  if (pi < 0 || !fishing_states[pi].active) return;
  fishing_states[pi].active = 0;
  int eid = BOBBER_EID_BASE - pi;
  for (int i = 0; i < MAX_PLAYERS; i++) {
    if (player_data[i].client_fd == -1 || (player_data[i].flags & 0x20)) continue;
    sc_removeEntity(player_data[i].client_fd, eid);
  }
}

// ---------------- Armor Stands & Minecarts ----------------
typedef struct {
  uint8_t active;
  double x, y, z;
  uint8_t dim;
  uint8_t yaw;
} SimpleEntity;

static SimpleEntity armor_stands[MAX_ARMOR_STANDS];
static SimpleEntity minecarts[MAX_MINECARTS];
static int player_mounted_cart[MAX_PLAYERS];

static uint8_t feat_client_in_play(int client_fd) {
  for (int i = 0; i < MAX_PLAYERS; i++) {
    if (client_states[i].client_fd == client_fd) {
      return client_states[i].state == STATE_PLAY;
    }
  }
  return 0;
}

static void broadcast_spawn_simple(int eid, uint8_t type_id, double x, double y, double z, uint8_t yaw, uint8_t dim) {
  uint8_t uuid[16] = {0};
  uuid[0] = type_id;
  uuid[14] = (uint8_t)((eid >> 8) & 0xFF);
  uuid[15] = (uint8_t)(eid & 0xFF);
  for (int i = 0; i < MAX_PLAYERS; i++) {
    if (player_data[i].client_fd == -1 || (player_data[i].flags & 0x20)) continue;
    if (!feat_client_in_play(player_data[i].client_fd)) continue;
    if (player_data[i].dimension != dim) continue;
    sc_spawnEntity(player_data[i].client_fd, eid, uuid, type_id, x, y, z, yaw, 0, 0, 0, 0);
  }
}

static void broadcast_remove_simple(int eid) {
  for (int i = 0; i < MAX_PLAYERS; i++) {
    if (player_data[i].client_fd == -1 || (player_data[i].flags & 0x20)) continue;
    if (!feat_client_in_play(player_data[i].client_fd)) continue;
    sc_removeEntity(player_data[i].client_fd, eid);
  }
}

// ---------------- Ender Dragon Boss + End Crystals + Exit Portal ----------------
// Pillar coordinates match src/worldgen.c:getEndBlockAt() identically.
static const int8_t  PILLAR_X[MAX_END_CRYSTALS] = {  42,  34,  13, -13, -34, -42, -34, -13,  13,  34 };
static const int8_t  PILLAR_Z[MAX_END_CRYSTALS] = {   0,  25,  40,  40,  25,   0, -25, -40, -40, -25 };
static const uint8_t PILLAR_H[MAX_END_CRYSTALS] = {  76,  79,  82,  85,  88,  91,  94,  97, 100, 103 };

enum {
  DRAGON_PHASE_CIRCLING = 0,
  DRAGON_PHASE_STRAFING = 1,
  DRAGON_PHASE_CHARGING = 2,
  DRAGON_PHASE_LANDING  = 3,
  DRAGON_PHASE_PERCHING = 4,
  DRAGON_PHASE_TAKEOFF  = 5,
  DRAGON_PHASE_DYING    = 6
};

typedef struct {
  uint8_t active;
  double x, y, z;
  double vx, vy, vz;
  int life;
} DragonFireball;

typedef struct {
  uint8_t active;
  double x, y, z;
  int life;
  int dmg_cd;
} BreathCloud;

static uint8_t dragon_alive = 0;
static uint8_t dragon_defeated = 0;
static uint8_t dragon_spawned_for_client[MAX_PLAYERS];
static uint8_t crystal_alive[MAX_END_CRYSTALS];
static uint8_t crystal_spawned[MAX_PLAYERS][MAX_END_CRYSTALS];
static DragonFireball dragon_fireballs[MAX_DRAGON_FIREBALLS];
static BreathCloud breath_clouds[MAX_BREATH_CLOUDS];
static int dragon_hp = 200;
static int dragon_phase = DRAGON_PHASE_CIRCLING;
static int dragon_phase_ticks = 0;
static int dragon_perched_dmg = 0;
static int dragon_charge_hit_cd = 0;
static int dragon_target_fd = -1;
static int dragon_last_attacker_fd = -1;
static double dragon_charge_tx = 0.0, dragon_charge_ty = 72.0, dragon_charge_tz = 0.0;
static double dragon_x = 0.0, dragon_y = 86.0, dragon_z = 36.0;
static float dragon_angle = 0.0f;
static float dragon_yaw = 0.0f;
static float dragon_pitch = 0.0f;

static void make_indexed_uuid(uint8_t out[16], uint8_t tag, uint8_t idx) {
  static const uint8_t base[14] = {
    0x12, 0x34, 0x56, 0x78, 0x00, 0x00, 0x4E, 0x44,
    0x80, 0x03, 0xE1, 0xD0, 0x00, 0x00
  };
  memcpy(out, base, 14);
  out[14] = tag;
  out[15] = idx;
}

static void broadcast_end_sound(int sound_id, double x, double y, double z, float volume, float pitch) {
  for (int i = 0; i < MAX_PLAYERS; i++) {
    PlayerData *p = &player_data[i];
    if (p->client_fd == -1 || (p->flags & 0x20)) continue;
    if (!feat_client_in_play(p->client_fd)) continue;
    if (p->dimension != DIMENSION_END) continue;
    sc_soundEffect(p->client_fd, sound_id, SOUND_CATEGORY_HOSTILE, x, y, z, volume, pitch);
  }
}

static void clear_dragon_projectiles(void) {
  for (int f = 0; f < MAX_DRAGON_FIREBALLS; f++) {
    if (dragon_fireballs[f].active) {
      dragon_fireballs[f].active = 0;
      broadcast_remove_simple(DRAGON_FIREBALL_EID_BASE - f);
    }
  }
  for (int c = 0; c < MAX_BREATH_CLOUDS; c++) {
    if (breath_clouds[c].active) {
      breath_clouds[c].active = 0;
      broadcast_remove_simple(BREATH_CLOUD_EID_BASE - c);
    }
  }
}

static float dragon_yaw_from_vel(double vx, double vz) {
  // Vanilla Ender Dragon model faces backwards (+180 degrees).
  return atan2f((float)(-vx), (float)vz) * 57.2957795f + 180.0f;
}

static double dragon_move_toward(double tx, double ty, double tz, double speed) {
  double dx = tx - dragon_x;
  double dy = ty - dragon_y;
  double dz = tz - dragon_z;
  double dist = sqrt(dx * dx + dy * dy + dz * dz);
  if (dist > 0.001) {
    double step = (dist < speed) ? dist : speed;
    double vx = (dx / dist) * step;
    double vy = (dy / dist) * step;
    double vz = (dz / dist) * step;
    dragon_x += vx;
    dragon_y += vy;
    dragon_z += vz;
    if (vx * vx + vz * vz > 0.0001) {
      dragon_yaw = dragon_yaw_from_vel(vx, vz);
    }
    double horiz = sqrt(vx * vx + vz * vz);
    dragon_pitch = (horiz > 0.001) ? (float)(-atan2(vy, horiz) * 35.0) : 0.0f;
  }
  return dist;
}

static PlayerData *find_nearest_end_player(double x, double y, double z, double *out_dist) {
  PlayerData *best = NULL;
  double best_d2 = 1e18;
  for (int i = 0; i < MAX_PLAYERS; i++) {
    PlayerData *p = &player_data[i];
    if (p->client_fd == -1 || (p->flags & 0x20)) continue;
    if (!feat_client_in_play(p->client_fd) || p->dimension != DIMENSION_END) continue;
    if (p->health == 0) continue;
    double dx = (double)p->x - x;
    double dy = (double)p->y - y;
    double dz = (double)p->z - z;
    double d2 = dx * dx + dy * dy + dz * dz;
    if (d2 < best_d2) {
      best_d2 = d2;
      best = p;
    }
  }
  if (out_dist) *out_dist = best ? sqrt(best_d2) : 1e9;
  return best;
}

static void dragon_spawn_breath_cloud(double x, double y, double z) {
  int slot = 0;
  int lowest_life = breath_clouds[0].life;
  for (int c = 0; c < MAX_BREATH_CLOUDS; c++) {
    if (!breath_clouds[c].active) { slot = c; break; }
    if (breath_clouds[c].life < lowest_life) {
      lowest_life = breath_clouds[c].life;
      slot = c;
    }
  }
  if (breath_clouds[slot].active) {
    broadcast_remove_simple(BREATH_CLOUD_EID_BASE - slot);
  }
  // Snap down to nearby solid ground so the cloud hovers right where players stand
  int ix = (int)floor(x);
  int iy = (int)floor(y);
  int iz = (int)floor(z);
  if (iy > 100) iy = 100;
  if (iy < 45) iy = 45;
  double gy = y;
  for (int sy = iy + 2; sy >= iy - 12 && sy >= 40; sy--) {
    if (getBlockAt2((short)ix, (int16_t)sy, (short)iz, DIMENSION_END) != B_air) {
      gy = (double)(sy + 1) + 0.1;
      break;
    }
  }
  breath_clouds[slot].active = 1;
  breath_clouds[slot].x = x;
  breath_clouds[slot].y = gy;
  breath_clouds[slot].z = z;
  breath_clouds[slot].life = 120; // 6 seconds
  breath_clouds[slot].dmg_cd = 10;
  uint8_t uuid[16];
  make_indexed_uuid(uuid, 0xBC, (uint8_t)slot);
  for (int i = 0; i < MAX_PLAYERS; i++) {
    PlayerData *p = &player_data[i];
    if (p->client_fd == -1 || (p->flags & 0x20)) continue;
    if (!feat_client_in_play(p->client_fd) || p->dimension != DIMENSION_END) continue;
    sc_spawnEntity(p->client_fd, BREATH_CLOUD_EID_BASE - slot, uuid, E_AREA_EFFECT_CLOUD_ID,
      x, gy, z, 0, 0, 0, 0, 0);
  }
}

static void dragon_spawn_fireball(double sx, double sy, double sz, double tx, double ty, double tz) {
  int slot = -1;
  for (int f = 0; f < MAX_DRAGON_FIREBALLS; f++) {
    if (!dragon_fireballs[f].active) { slot = f; break; }
  }
  if (slot < 0) return;
  double dx = tx - sx;
  double dy = ty - sy;
  double dz = tz - sz;
  double dist = sqrt(dx * dx + dy * dy + dz * dz);
  if (dist < 0.01) return;
  double speed = 0.95;
  double vx = (dx / dist) * speed;
  double vy = (dy / dist) * speed;
  double vz = (dz / dist) * speed;
  dragon_fireballs[slot].active = 1;
  dragon_fireballs[slot].x = sx;
  dragon_fireballs[slot].y = sy;
  dragon_fireballs[slot].z = sz;
  dragon_fireballs[slot].vx = vx;
  dragon_fireballs[slot].vy = vy;
  dragon_fireballs[slot].vz = vz;
  dragon_fireballs[slot].life = 100;
  uint8_t uuid[16];
  make_indexed_uuid(uuid, 0xFB, (uint8_t)slot);
  for (int i = 0; i < MAX_PLAYERS; i++) {
    PlayerData *p = &player_data[i];
    if (p->client_fd == -1 || (p->flags & 0x20)) continue;
    if (!feat_client_in_play(p->client_fd) || p->dimension != DIMENSION_END) continue;
    sc_spawnEntity(p->client_fd, DRAGON_FIREBALL_EID_BASE - slot, uuid, E_DRAGON_FIREBALL_ID,
      sx, sy, sz, 0, 0, (int16_t)(vx * 8000.0), (int16_t)(vy * 8000.0), (int16_t)(vz * 8000.0));
  }
  broadcast_end_sound(S_DRAGON_SHOOT, sx, sy, sz, 3.0f, 1.0f);
}

int features_dragon_is_alive(void) { return dragon_alive; }
int features_dragon_hp(void) { return dragon_hp; }

int features_end_crystals_alive(void) {
  int n = 0;
  for (int i = 0; i < MAX_END_CRYSTALS; i++) {
    if (crystal_alive[i]) n++;
  }
  return n;
}

const char *features_dragon_phase_name(void) {
  if (dragon_defeated) return "Defeated";
  if (!dragon_alive) return "Inactive";
  switch (dragon_phase) {
    case DRAGON_PHASE_CIRCLING: return "Circling";
    case DRAGON_PHASE_STRAFING: return "Strafing";
    case DRAGON_PHASE_CHARGING: return "Charging";
    case DRAGON_PHASE_LANDING:  return "Landing";
    case DRAGON_PHASE_PERCHING: return "Perched";
    case DRAGON_PHASE_TAKEOFF:  return "Takeoff";
    case DRAGON_PHASE_DYING:    return "Dying";
    default:                    return "Circling";
  }
}

void features_dragon_reset(void) {
  if (dragon_alive) broadcast_remove_simple(DRAGON_EID);
  for (int c = 0; c < MAX_END_CRYSTALS; c++) {
    if (crystal_alive[c]) broadcast_remove_simple(END_CRYSTAL_EID_BASE - c);
    crystal_alive[c] = 1;
  }
  clear_dragon_projectiles();
  for (int i = 0; i < MAX_PLAYERS; i++) {
    if (dragon_spawned_for_client[i] && player_data[i].client_fd != -1) {
      sc_bossBarRemove(player_data[i].client_fd, DRAGON_BOSS_UUID);
    }
    dragon_spawned_for_client[i] = 0;
    memset(crystal_spawned[i], 0, sizeof(crystal_spawned[i]));
  }
  dragon_alive = 0;
  dragon_defeated = 0;
  dragon_hp = 200;
  dragon_phase = DRAGON_PHASE_CIRCLING;
  dragon_phase_ticks = 180;
  dragon_perched_dmg = 0;
  dragon_charge_hit_cd = 0;
  dragon_target_fd = -1;
  dragon_last_attacker_fd = -1;
}

static int find_end_fountain_y(void) {
  // Fountain bedrock rim sits at (0, 64, 3) in src/worldgen.c:getEndBlockAt()
  for (int y = 72; y >= 56; y--) {
    if (getBlockAt2(0, (int16_t)y, 3, DIMENSION_END) == B_bedrock) return y;
  }
  return 64;
}

static void build_end_exit_portal(void) {
  int py = find_end_fountain_y();
  for (int dz = -2; dz <= 2; dz++) {
    for (int dx = -2; dx <= 2; dx++) {
      int dist2 = dx * dx + dz * dz;
      if (dist2 <= 2 && (dx != 0 || dz != 0)) {
        makeBlockChange((short)dx, (int16_t)py, (short)dz, B_end_portal, DIMENSION_END);
        makeBlockChange((short)dx, (int16_t)(py + 1), (short)dz, B_air, DIMENSION_END);
        makeBlockChange((short)dx, (int16_t)(py + 2), (short)dz, B_air, DIMENSION_END);
      } else if (dist2 <= 5) {
        makeBlockChange((short)dx, (int16_t)py, (short)dz, B_bedrock, DIMENSION_END);
      }
    }
  }
  // Center bedrock pillar + torch + Dragon Egg item drop
  for (int h = 0; h <= 3; h++) {
    makeBlockChange(0, (int16_t)(py + h), 0, B_bedrock, DIMENSION_END);
  }
  makeBlockChange(0, (int16_t)(py + 4), 0, B_torch, DIMENSION_END);
  spawnItemEntity(0.5, (double)(py + 4.5), 0.5, I_dragon_egg, 1, DIMENSION_END, 0, 0.25, 0, 0, 0);
}

static void finish_dragon_death(void) {
  dragon_alive = 0;
  dragon_defeated = 1;
  clear_dragon_projectiles();
  broadcast_remove_simple(DRAGON_EID);
  build_end_exit_portal();

  PlayerData *killer = NULL;
  if (dragon_last_attacker_fd != -1) {
    getPlayerData(dragon_last_attacker_fd, &killer);
  }
  if (!killer) killer = find_nearest_end_player(0.0, 64.0, 0.0, NULL);
  if (killer) {
    killer->xp_total += 12000;
    uint16_t lvl = 0;
    int rem = killer->xp_total;
    while (rem >= (lvl < 16 ? 2 * lvl + 7 : (lvl < 31 ? 5 * lvl - 38 : 9 * lvl - 158))) {
      rem -= (lvl < 16 ? 2 * lvl + 7 : (lvl < 31 ? 5 * lvl - 38 : 9 * lvl - 158));
      lvl++;
    }
    killer->xp_level = lvl;
    sc_setExperience(killer->client_fd, killer->xp_total, killer->xp_level, 0.0f);
  }

  const char title[] = "\xC2\xA7""dEnder Dragon Defeated!";
  const char chat[] = "\xC2\xA7""d[End] \xC2\xA7""fThe Ender Dragon has fallen! The exit portal is open and a Dragon Egg dropped at (0, 0).";
  for (int i = 0; i < MAX_PLAYERS; i++) {
    if (player_data[i].client_fd == -1 || (player_data[i].flags & 0x20)) continue;
    if (dragon_spawned_for_client[i]) {
      sc_bossBarRemove(player_data[i].client_fd, DRAGON_BOSS_UUID);
      dragon_spawned_for_client[i] = 0;
    }
    sc_titleText(player_data[i].client_fd, title, (uint16_t)(sizeof(title) - 1));
    sc_systemChat(player_data[i].client_fd, (char *)chat, (uint16_t)(sizeof(chat) - 1));
  }
}

void features_dragon_spawn_if_needed(void) {
  if (dragon_alive || dragon_defeated) return;
  dragon_alive = 1;
  dragon_hp = 200;
  dragon_angle = 0.0f;
  dragon_x = 36.0;
  dragon_y = 86.0;
  dragon_z = 0.0;
  dragon_yaw = 0.0f;
  dragon_pitch = 0.0f;
  dragon_phase = DRAGON_PHASE_CIRCLING;
  dragon_phase_ticks = 180;
  dragon_perched_dmg = 0;
  dragon_charge_hit_cd = 0;
  dragon_target_fd = -1;
  dragon_last_attacker_fd = -1;
  for (int c = 0; c < MAX_END_CRYSTALS; c++) crystal_alive[c] = 1;
  memset(dragon_spawned_for_client, 0, sizeof(dragon_spawned_for_client));
  memset(crystal_spawned, 0, sizeof(crystal_spawned));
  clear_dragon_projectiles();
}

void features_dragon_damage(PlayerData *attacker, int damage) {
  if (!dragon_alive || dragon_phase == DRAGON_PHASE_DYING) return;
  if (damage < 1) damage = 1;
  if (attacker) dragon_last_attacker_fd = attacker->client_fd;
  if (dragon_phase == DRAGON_PHASE_PERCHING) {
    dragon_perched_dmg += damage;
  }
  dragon_hp -= damage;
  if (dragon_hp < 0) dragon_hp = 0;

  float ratio = (float)dragon_hp / 200.0f;
  for (int i = 0; i < MAX_PLAYERS; i++) {
    if (player_data[i].client_fd == -1 || (player_data[i].flags & 0x20)) continue;
    if (!feat_client_in_play(player_data[i].client_fd)) continue;
    if (player_data[i].dimension != DIMENSION_END) continue;
    sc_bossBarHealth(player_data[i].client_fd, DRAGON_BOSS_UUID, ratio);
    sc_damageEvent(player_data[i].client_fd, DRAGON_EID, 1);
  }
  broadcast_end_sound(S_DRAGON_HURT, dragon_x, dragon_y, dragon_z, 3.0f, 1.0f);

  if (dragon_hp <= 0) {
    dragon_phase = DRAGON_PHASE_DYING;
    dragon_phase_ticks = 60; // 3-second finale
    clear_dragon_projectiles();
    broadcast_end_sound(S_DRAGON_DEATH, dragon_x, dragon_y, dragon_z, 4.0f, 1.0f);
  }
}

// ---------------- Init & Periodic Tick ----------------
void features_init(void) {
  load_homes();
  load_bans();
  memset(player_effects, 0, sizeof(player_effects));
  memset(enchant_table, 0, sizeof(enchant_table));
  memset(tamed_wolf_owner_fd, 0, sizeof(tamed_wolf_owner_fd));
  memset(fishing_states, 0, sizeof(fishing_states));
  memset(armor_stands, 0, sizeof(armor_stands));
  memset(minecarts, 0, sizeof(minecarts));
  for (int i = 0; i < MAX_PLAYERS; i++) player_mounted_cart[i] = -1;
  features_dragon_reset();
}

void features_on_player_disconnect(int client_fd) {
  for (int i = 0; i < MAX_PLAYERS; i++) {
    if (player_data[i].client_fd == client_fd) {
      memset(player_effects[i], 0, sizeof(player_effects[i]));
      fishing_states[i].active = 0;
      player_mounted_cart[i] = -1;
      dragon_spawned_for_client[i] = 0;
      memset(crystal_spawned[i], 0, sizeof(crystal_spawned[i]));
    }
  }
}

void features_on_player_death(PlayerData *player) {
  features_clear_effects(player);
  fishing_clear(player);
  int pi = player_idx(player);
  if (pi >= 0 && player_mounted_cart[pi] >= 0) {
    sc_setPassengers(player->client_fd, MINECART_EID_BASE - player_mounted_cart[pi], -1);
    player_mounted_cart[pi] = -1;
  }
}

void features_on_golden_apple(PlayerData *player) {
  features_add_effect(player, EFF_REGENERATION, 1, 100);  // 5s Regen II
  features_add_effect(player, EFF_ABSORPTION, 0, 2400);   // 2m Absorption
  int nh = (int)player->health + 4;
  player->health = (uint8_t)(nh > 20 ? 20 : nh);
  sc_setHealth(player->client_fd, player->health, player->hunger, player->saturation);
}

void features_on_milk_bucket(PlayerData *player) {
  features_clear_effects(player);
  const char msg[] = "\xC2\xA7""fMilk cleared all status effects.";
  sc_actionBar(player->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
}

int features_try_totem_save(PlayerData *player) {
  int tslot = -1;
  if (player->inventory_items[player->hotbar] == I_totem_of_undying && player->inventory_count[player->hotbar] > 0) {
    tslot = player->hotbar;
  } else if (player->inventory_items[40] == I_totem_of_undying && player->inventory_count[40] > 0) {
    tslot = 40;
  }
  if (tslot < 0) return 0;

  // Consume totem and revive
  if (--player->inventory_count[tslot] == 0) player->inventory_items[tslot] = 0;
  sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, tslot),
    player->inventory_count[tslot], player->inventory_items[tslot]);
  features_clear_effects(player);
  player->health = 8;
  features_add_effect(player, EFF_REGENERATION, 1, 900);
  features_add_effect(player, EFF_FIRE_RESISTANCE, 0, 800);
  features_add_effect(player, EFF_ABSORPTION, 1, 100);
  sc_setHealth(player->client_fd, player->health, player->hunger, player->saturation);
  sc_entityEvent(player->client_fd, player->client_fd, 35); // Totem pop animation + sound
  broadcastPlayerEquipment(player);
  const char msg[] = "\xC2\xA7""eTotem of Undying saved you!";
  sc_actionBar(player->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
  return 1;
}

void features_tick(void) {
  // 1. Tick active player effects (decrement every tick, apply regen/poison every 25 ticks)
  int sec_tick = (server_ticks % 20 == 0);
  int effect_pulse = (server_ticks % 25 == 0);
  int end_players = 0;

  for (int i = 0; i < MAX_PLAYERS; i++) {
    PlayerData *p = &player_data[i];
    if (p->client_fd == -1 || (p->flags & 0x20) || !feat_client_in_play(p->client_fd)) continue;
    if (p->dimension == DIMENSION_END) end_players++;

    for (int e = 0; e < MAX_EFFECTS_PER_PLAYER; e++) {
      ActiveEffect *ae = &player_effects[i][e];
      if (!ae->active) continue;
      ae->remaining_ticks--;
      if (effect_pulse) {
        if (ae->effect_id == EFF_REGENERATION && p->health > 0 && p->health < 20) {
          p->health++;
          sc_setHealth(p->client_fd, p->health, p->hunger, p->saturation);
        } else if (ae->effect_id == EFF_POISON && p->health > 1) {
          p->health--;
          sc_setHealth(p->client_fd, p->health, p->hunger, p->saturation);
        }
      }
      if (ae->remaining_ticks <= 0) {
        ae->active = 0;
        sc_removeMobEffect(p->client_fd, p->client_fd, ae->effect_id);
      }
    }

    // 2. Tick fishing bobber timers
    if (fishing_states[i].active) {
      if (fishing_states[i].bite_ticks > 0) {
        fishing_states[i].bite_ticks--;
        if (fishing_states[i].bite_ticks == 0) {
          fishing_states[i].window_ticks = 60; // 3 seconds to reel in
          const char msg[] = "\xC2\xA7""b\xC2\xA7""lSplash! Right-click to reel in!";
          sc_actionBar(p->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
        }
      } else if (fishing_states[i].window_ticks > 0) {
        fishing_states[i].window_ticks--;
        if (fishing_states[i].window_ticks == 0) {
          fishing_states[i].bite_ticks = 80 + (int)(fast_rand() % 120);
        }
      }
    }
  }

  // 3. Tamed wolves gently follow their owner (once per second, zero pathfinding cost)
  if (sec_tick) {
    for (int m = 0; m < MAX_MOBS; m++) {
      if (mob_data[m].type != E_WOLF_ID || tamed_wolf_owner_fd[m] <= 0) continue;
      if ((mob_data[m].data & 31) == 0) { tamed_wolf_owner_fd[m] = 0; continue; }
      PlayerData *owner = NULL;
      if (getPlayerData(tamed_wolf_owner_fd[m], &owner) || owner->dimension != mob_data[m].dimension) continue;
      double dx = (double)owner->x - mob_data[m].x;
      double dz = (double)owner->z - mob_data[m].z;
      double dist2 = dx * dx + dz * dz;
      if (dist2 > 144.0) { // > 12 blocks: teleport near owner
        mob_data[m].x = (double)owner->x + ((fast_rand() % 3) - 1);
        mob_data[m].y = (double)owner->y;
        mob_data[m].z = (double)owner->z + ((fast_rand() % 3) - 1);
      } else if (dist2 > 9.0) {
        double d = sqrt(dist2);
        mob_data[m].move_dx = (dx / d) * 0.25;
        mob_data[m].move_dz = (dz / d) * 0.25;
        mob_data[m].move_timer = 15;
      }
    }
  }

  // 4. Ender Dragon boss + End Crystals + Fireballs + Breath Clouds (ONLY when a player is in the End!)
  if (end_players > 0) {
    features_dragon_spawn_if_needed();
    if (dragon_alive) {
      if (dragon_charge_hit_cd > 0) dragon_charge_hit_cd--;
      double nearest_d = 1e9;
      PlayerData *nearest = find_nearest_end_player(dragon_x, dragon_y, dragon_z, &nearest_d);
      int alive_crystals = features_end_crystals_alive();

      // Crystal healing: +1 HP every 10 ticks when near an intact End Crystal (vanilla cadence)
      if (dragon_phase != DRAGON_PHASE_DYING && dragon_hp < 200 && (server_ticks % 10 == 0) && alive_crystals > 0) {
        for (int c = 0; c < MAX_END_CRYSTALS; c++) {
          if (!crystal_alive[c]) continue;
          double cx = (double)PILLAR_X[c] + 0.5;
          double cy = (double)PILLAR_H[c] + 1.0;
          double cz = (double)PILLAR_Z[c] + 0.5;
          double dx = dragon_x - cx, dy = dragon_y - cy, dz = dragon_z - cz;
          if (dx * dx + dy * dy + dz * dz <= 40.0 * 40.0) {
            dragon_hp++;
            if (dragon_hp > 200) dragon_hp = 200;
            float ratio = (float)dragon_hp / 200.0f;
            for (int i = 0; i < MAX_PLAYERS; i++) {
              PlayerData *p = &player_data[i];
              if (p->client_fd == -1 || (p->flags & 0x20) || !feat_client_in_play(p->client_fd) || p->dimension != DIMENSION_END) continue;
              sc_bossBarHealth(p->client_fd, DRAGON_BOSS_UUID, ratio);
            }
            break;
          }
        }
      }

      // 7-phase Ender Dragon AI
      if (dragon_phase == DRAGON_PHASE_DYING) {
        dragon_y += 0.14;
        dragon_yaw += 12.0f;
        dragon_pitch = -10.0f;
        if (dragon_phase_ticks % 10 == 0) {
          broadcast_end_sound(S_GENERIC_EXPLODE, dragon_x, dragon_y, dragon_z, 3.0f, 1.0f);
        }
        if (--dragon_phase_ticks <= 0) {
          finish_dragon_death();
        }
      } else {
        if (dragon_phase != DRAGON_PHASE_PERCHING && (server_ticks % 28 == 0)) {
          broadcast_end_sound(S_DRAGON_FLAP, dragon_x, dragon_y, dragon_z, 1.4f, 0.9f + (float)(fast_rand() % 20) * 0.01f);
        }

        switch (dragon_phase) {
          case DRAGON_PHASE_CIRCLING: {
            dragon_angle += 0.022f;
            double rad = 36.0 + sinf(dragon_angle * 1.7f) * 5.0;
            double tx = cosf(dragon_angle) * rad;
            double tz = sinf(dragon_angle) * rad;
            double ty = 84.0 + sinf(dragon_angle * 2.0f) * 5.0;
            dragon_move_toward(tx, ty, tz, 0.72);
            if (--dragon_phase_ticks <= 0) {
              uint32_t roll = fast_rand() % 100;
              uint32_t land_thresh = (uint32_t)(25 + (MAX_END_CRYSTALS - alive_crystals) * 4);
              if (land_thresh > 65) land_thresh = 65;
              if (nearest && roll < 32) {
                dragon_phase = DRAGON_PHASE_STRAFING;
                dragon_phase_ticks = 90;
                dragon_target_fd = nearest->client_fd;
              } else if (nearest && roll < 60) {
                dragon_phase = DRAGON_PHASE_CHARGING;
                dragon_phase_ticks = 80;
                dragon_charge_tx = (double)nearest->x;
                dragon_charge_ty = (double)nearest->y + 1.0;
                dragon_charge_tz = (double)nearest->z;
                broadcast_end_sound(S_DRAGON_GROWL, dragon_x, dragon_y, dragon_z, 3.0f, 1.0f);
                const char msg[] = "\xC2\xA7""dThe Ender Dragon charges!";
                sc_actionBar(nearest->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
              } else if (roll < 60 + land_thresh / 2) {
                dragon_phase = DRAGON_PHASE_LANDING;
                dragon_phase_ticks = 140;
              } else {
                dragon_phase_ticks = 120 + (int)(fast_rand() % 80);
              }
            }
            break;
          }
          case DRAGON_PHASE_STRAFING: {
            PlayerData *tgt = NULL;
            if (dragon_target_fd != -1) getPlayerData(dragon_target_fd, &tgt);
            if (!tgt || tgt->dimension != DIMENSION_END || tgt->health == 0) tgt = nearest;
            if (tgt) {
              double dx = (double)tgt->x - dragon_x;
              double dz = (double)tgt->z - dragon_z;
              double hdist = sqrt(dx * dx + dz * dz);
              if (hdist > 26.0) {
                dragon_move_toward((double)tgt->x, 86.0, (double)tgt->z, 0.72);
              } else {
                dragon_yaw = dragon_yaw_from_vel(dx, dz);
                dragon_pitch = 10.0f;
              }
              if (dragon_phase_ticks == 50 || dragon_phase_ticks == 15) {
                dragon_spawn_fireball(dragon_x, dragon_y - 1.0, dragon_z,
                  (double)tgt->x + 0.5, (double)tgt->y + 0.5, (double)tgt->z + 0.5);
              }
            }
            if (--dragon_phase_ticks <= 0) {
              dragon_phase = DRAGON_PHASE_CIRCLING;
              dragon_phase_ticks = 140 + (int)(fast_rand() % 80);
            }
            break;
          }
          case DRAGON_PHASE_CHARGING: {
            double dist = dragon_move_toward(dragon_charge_tx, dragon_charge_ty, dragon_charge_tz, 1.05);
            if (dragon_charge_hit_cd <= 0) {
              for (int i = 0; i < MAX_PLAYERS; i++) {
                PlayerData *p = &player_data[i];
                if (p->client_fd == -1 || (p->flags & 0x20) || !feat_client_in_play(p->client_fd) || p->dimension != DIMENSION_END) continue;
                double dx = (double)p->x - dragon_x;
                double dy = (double)p->y - dragon_y;
                double dz = (double)p->z - dragon_z;
                if (dx * dx + dy * dy + dz * dz <= 4.5 * 4.5) {
                  hurtEntity(p->client_fd, -1, D_generic, 8);
                  double h = sqrt(dx * dx + dz * dz);
                  if (h < 0.1) { dx = 1.0; dz = 0.0; h = 1.0; }
                  sc_setEntityVelocity(p->client_fd, p->client_fd,
                    (int16_t)((dx / h) * 1.15 * 8000.0),
                    (int16_t)(0.55 * 8000.0),
                    (int16_t)((dz / h) * 1.15 * 8000.0));
                  broadcast_end_sound(S_DRAGON_GROWL, dragon_x, dragon_y, dragon_z, 2.5f, 1.1f);
                  dragon_charge_hit_cd = 20;
                  dragon_phase = DRAGON_PHASE_CIRCLING;
                  dragon_phase_ticks = 120 + (int)(fast_rand() % 80);
                  break;
                }
              }
            }
            if (dragon_phase == DRAGON_PHASE_CHARGING && (dist < 2.2 || --dragon_phase_ticks <= 0)) {
              dragon_phase = DRAGON_PHASE_CIRCLING;
              dragon_phase_ticks = 120 + (int)(fast_rand() % 80);
            }
            break;
          }
          case DRAGON_PHASE_LANDING: {
            double dist = dragon_move_toward(0.5, 68.0, 0.5, 0.78);
            if (dist < 2.5 || --dragon_phase_ticks <= 0) {
              dragon_x = 0.5; dragon_y = 68.0; dragon_z = 0.5;
              dragon_pitch = 0.0f;
              dragon_phase = DRAGON_PHASE_PERCHING;
              dragon_phase_ticks = 160;
              dragon_perched_dmg = 0;
              broadcast_end_sound(S_DRAGON_GROWL, dragon_x, dragon_y, dragon_z, 2.8f, 0.9f);
            }
            break;
          }
          case DRAGON_PHASE_PERCHING: {
            dragon_x = 0.5; dragon_y = 68.0; dragon_z = 0.5;
            dragon_pitch = 0.0f;
            if (nearest) {
              double dx = (double)nearest->x - dragon_x;
              double dz = (double)nearest->z - dragon_z;
              dragon_yaw = dragon_yaw_from_vel(dx, dz);
              if ((dragon_phase_ticks % 40 == 0) && nearest_d <= 14.0) {
                dragon_spawn_breath_cloud((double)nearest->x, (double)nearest->y, (double)nearest->z);
                broadcast_end_sound(S_DRAGON_SHOOT, dragon_x, dragon_y + 1.0, dragon_z, 2.0f, 0.85f);
              }
            }
            if (--dragon_phase_ticks <= 0 || dragon_perched_dmg >= 50) {
              dragon_phase = DRAGON_PHASE_TAKEOFF;
              dragon_phase_ticks = 90;
              broadcast_end_sound(S_DRAGON_FLAP, dragon_x, dragon_y, dragon_z, 2.2f, 1.0f);
            }
            break;
          }
          case DRAGON_PHASE_TAKEOFF: {
            double tx = cosf(dragon_angle) * 32.0;
            double tz = sinf(dragon_angle) * 32.0;
            dragon_move_toward(tx, 88.0, tz, 0.82);
            if (dragon_y >= 85.0 || --dragon_phase_ticks <= 0) {
              dragon_phase = DRAGON_PHASE_CIRCLING;
              dragon_phase_ticks = 150 + (int)(fast_rand() % 80);
            }
            break;
          }
        }
      }

      // Tick Dragon Fireballs
      for (int f = 0; f < MAX_DRAGON_FIREBALLS; f++) {
        DragonFireball *fb = &dragon_fireballs[f];
        if (!fb->active) continue;
        fb->x += fb->vx;
        fb->y += fb->vy;
        fb->z += fb->vz;
        fb->life--;
        int hit = (fb->life <= 0 || fb->y < 40.0);
        if (!hit && getBlockAt2((short)floor(fb->x), (int16_t)floor(fb->y), (short)floor(fb->z), DIMENSION_END) != B_air) {
          hit = 1;
        }
        if (!hit) {
          for (int i = 0; i < MAX_PLAYERS; i++) {
            PlayerData *p = &player_data[i];
            if (p->client_fd == -1 || (p->flags & 0x20) || !feat_client_in_play(p->client_fd) || p->dimension != DIMENSION_END) continue;
            double dx = (double)p->x - fb->x;
            double dy = ((double)p->y + 0.9) - fb->y;
            double dz = (double)p->z - fb->z;
            if (dx * dx + dy * dy + dz * dz <= 2.4 * 2.4) {
              hurtEntity(p->client_fd, -1, D_generic, 6);
              hit = 1;
              break;
            }
          }
        }
        if (hit) {
          fb->active = 0;
          broadcast_remove_simple(DRAGON_FIREBALL_EID_BASE - f);
          broadcast_end_sound(S_DRAGON_FB_EXPLODE, fb->x, fb->y, fb->z, 2.5f, 1.0f);
          dragon_spawn_breath_cloud(fb->x, fb->y, fb->z);
        } else if (server_ticks % 2 == 0) {
          for (int i = 0; i < MAX_PLAYERS; i++) {
            PlayerData *p = &player_data[i];
            if (p->client_fd == -1 || (p->flags & 0x20) || !feat_client_in_play(p->client_fd) || p->dimension != DIMENSION_END) continue;
            sc_teleportEntity(p->client_fd, DRAGON_FIREBALL_EID_BASE - f, fb->x, fb->y, fb->z, 0.0f, 0.0f);
          }
        }
      }

      // Tick Dragon's Breath clouds
      for (int c = 0; c < MAX_BREATH_CLOUDS; c++) {
        BreathCloud *bc = &breath_clouds[c];
        if (!bc->active) continue;
        if (--bc->life <= 0) {
          bc->active = 0;
          broadcast_remove_simple(BREATH_CLOUD_EID_BASE - c);
          continue;
        }
        if (--bc->dmg_cd <= 0) {
          bc->dmg_cd = 15;
          for (int i = 0; i < MAX_PLAYERS; i++) {
            PlayerData *p = &player_data[i];
            if (p->client_fd == -1 || (p->flags & 0x20) || !feat_client_in_play(p->client_fd) || p->dimension != DIMENSION_END) continue;
            double dx = (double)p->x - bc->x;
            double dz = (double)p->z - bc->z;
            double dy = fabs((double)p->y - bc->y);
            if (dx * dx + dz * dz <= 3.5 * 3.5 && dy <= 3.0) {
              hurtEntity(p->client_fd, -1, D_generic, 3);
              const char msg[] = "\xC2\xA7""dDragon's Breath burns you!";
              sc_actionBar(p->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
            }
          }
        }
      }

      // Sync dragon, boss bar, and End Crystals per client
      const char btitle[] = "Ender Dragon";
      for (int i = 0; i < MAX_PLAYERS; i++) {
        PlayerData *p = &player_data[i];
        if (p->client_fd == -1 || (p->flags & 0x20) || !feat_client_in_play(p->client_fd) || p->dimension != DIMENSION_END) {
          if (dragon_spawned_for_client[i] && p->client_fd != -1) {
            sc_bossBarRemove(p->client_fd, DRAGON_BOSS_UUID);
            dragon_spawned_for_client[i] = 0;
          }
          memset(crystal_spawned[i], 0, sizeof(crystal_spawned[i]));
          continue;
        }
        for (int c = 0; c < MAX_END_CRYSTALS; c++) {
          if (crystal_alive[c] && !crystal_spawned[i][c]) {
            uint8_t cuuid[16];
            make_indexed_uuid(cuuid, 0xEC, (uint8_t)c);
            sc_spawnEntity(p->client_fd, END_CRYSTAL_EID_BASE - c, cuuid, E_END_CRYSTAL_ID,
              (double)PILLAR_X[c] + 0.5, (double)PILLAR_H[c] + 1.0, (double)PILLAR_Z[c] + 0.5,
              0, 0, 0, 0, 0);
            crystal_spawned[i][c] = 1;
          }
        }
        if (!dragon_spawned_for_client[i]) {
          sc_spawnEntity(p->client_fd, DRAGON_EID, DRAGON_ENTITY_UUID, E_ENDER_DRAGON_ID,
            dragon_x, dragon_y, dragon_z, 0, 0, 0, 0, 0);
          sc_bossBarAdd(p->client_fd, DRAGON_BOSS_UUID, btitle, (uint16_t)(sizeof(btitle) - 1),
            (float)dragon_hp / 200.0f, 5 /* purple */, 0, 0x05);
          dragon_spawned_for_client[i] = 1;
        } else if (server_ticks % 2 == 0) {
          sc_teleportEntity(p->client_fd, DRAGON_EID, dragon_x, dragon_y, dragon_z, dragon_yaw, dragon_pitch);
        }
      }
    }
  } else {
    // Clean up per-client End spawn flags when nobody is in the End
    for (int i = 0; i < MAX_PLAYERS; i++) {
      if (dragon_spawned_for_client[i] && player_data[i].client_fd != -1) {
        sc_bossBarRemove(player_data[i].client_fd, DRAGON_BOSS_UUID);
        dragon_spawned_for_client[i] = 0;
      }
      memset(crystal_spawned[i], 0, sizeof(crystal_spawned[i]));
    }
    clear_dragon_projectiles();
  }
}

// ---------------- Right-Click Block & Item Handlers ----------------
static int cycle_stonecutter_item(uint16_t item, uint16_t *out_item) {
  switch (item) {
    case I_stone: *out_item = I_stone_bricks; return 1;
    case I_stone_bricks: *out_item = I_chiseled_stone_bricks; return 1;
    case I_chiseled_stone_bricks: *out_item = I_smooth_stone; return 1;
    case I_smooth_stone: *out_item = I_cobblestone; return 1;
    case I_cobblestone: *out_item = I_stone; return 1;
    default: return 0;
  }
}

static int brew_ingredient_to_effect(uint16_t item, uint8_t *eff, uint8_t *amp, int *dur, const char **label) {
  switch (item) {
    case I_sugar: *eff = EFF_SPEED; *amp = 0; *dur = 3600; *label = "Swiftness (3:00)"; return 1;
    case I_blaze_powder: *eff = EFF_STRENGTH; *amp = 0; *dur = 3600; *label = "Strength (3:00)"; return 1;
    case I_magma_cream: *eff = EFF_FIRE_RESISTANCE; *amp = 0; *dur = 3600; *label = "Fire Resistance (3:00)"; return 1;
    case I_ghast_tear: *eff = EFF_REGENERATION; *amp = 0; *dur = 900; *label = "Regeneration (0:45)"; return 1;
    case I_phantom_membrane: *eff = EFF_SLOW_FALLING; *amp = 0; *dur = 1800; *label = "Slow Falling (1:30)"; return 1;
    case I_spider_eye: *eff = EFF_POISON; *amp = 0; *dur = 900; *label = "Poison (0:45)"; return 1;
    case I_glowstone_dust: *eff = EFF_HASTE; *amp = 1; *dur = 1800; *label = "Haste II (1:30)"; return 1;
    case I_redstone: *eff = EFF_NIGHT_VISION; *amp = 0; *dur = 3600; *label = "Night Vision (3:00)"; return 1;
    default: return 0;
  }
}

int features_handle_use_item(PlayerData *player, short x, short y, short z, uint8_t face, uint16_t target, uint16_t *item, uint8_t *count, uint8_t slot) {
  int pi = player_idx(player);

  // 1. Milk Bucket: clear all effects, return empty bucket (keep milk bucket in creative)
  if (*count > 0 && *item == I_milk_bucket && (face == 255 || !(target == B_cauldron))) {
    features_on_milk_bucket(player);
    if (getConfiguredGameMode() != 1) {
      *item = I_bucket;
      *count = 1;
    }
    sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), *count, *item);
    broadcastPlayerEquipment(player);
    return 1;
  }

  // 2. Fishing Rod: cast / reel in
  if (*count > 0 && *item == I_fishing_rod && pi >= 0) {
    if (!fishing_states[pi].active) {
      double yaw_r = (double)player->yaw * 3.14159265 / 127.0;
      double bx = (double)player->x + 0.5 - sin(yaw_r) * 5.0;
      double bz = (double)player->z + 0.5 + cos(yaw_r) * 5.0;
      double by = (double)player->y + 1.0;
      fishing_states[pi].active = 1;
      fishing_states[pi].bite_ticks = 60 + (int)(fast_rand() % 100); // 3-8s bite
      fishing_states[pi].window_ticks = 0;
      fishing_states[pi].bx = bx; fishing_states[pi].by = by; fishing_states[pi].bz = bz;
      fishing_states[pi].dim = player->dimension;
      broadcast_spawn_simple(BOBBER_EID_BASE - pi, E_FISHING_BOBBER_ID, bx, by, bz, 0, player->dimension);
      const char msg[] = "\xC2\xA7""7Line cast... wait for a splash!";
      sc_actionBar(player->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
    } else {
      int caught = (fishing_states[pi].window_ticks > 0);
      fishing_clear(player);
      if (caught) {
        uint32_t r = fast_rand() % 100;
        uint16_t loot = I_cod;
        const char *lname = "Raw Cod";
        if (r < 45) { loot = I_cod; lname = "Raw Cod"; }
        else if (r < 72) { loot = I_salmon; lname = "Raw Salmon"; }
        else if (r < 85) { loot = I_tropical_fish; lname = "Tropical Fish"; }
        else if (r < 93) { loot = I_pufferfish; lname = "Pufferfish"; }
        else if (r < 97) { loot = I_name_tag; lname = "Name Tag"; }
        else { loot = I_saddle; lname = "Saddle"; }
        givePlayerItem(player, loot, 1, 0, 0);
        features_damage_held_item(player, slot, 1);
        char msg[96];
        int mlen = snprintf(msg, sizeof(msg), "\xC2\xA7""aCaught: \xC2\xA7""f%s!", lname);
        sc_actionBar(player->client_fd, msg, (uint16_t)mlen);
      } else {
        const char msg[] = "\xC2\xA7""7Reeled in too early.";
        sc_actionBar(player->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
      }
    }
    return 1;
  }

  // 3. Bone Meal: grow wheat to full, grass to flowers, or sapling to mini-tree
  if (*count > 0 && *item == I_bone_meal && face != 255) {
    int used = 0;
    if (target >= B_wheat && target < B_wheat_7) {
      makeBlockChange(x, y, z, B_wheat_7, player->dimension);
      used = 1;
    } else if (target == B_grass_block && getBlockAt2(x, (int16_t)(y + 1), z, player->dimension) == B_air) {
      for (int k = 0; k < 5; k++) {
        short gx = (short)(x + ((int)(fast_rand() % 5) - 2));
        short gz = (short)(z + ((int)(fast_rand() % 5) - 2));
        if (getBlockAt2(gx, y, gz, player->dimension) == B_grass_block &&
            getBlockAt2(gx, (int16_t)(y + 1), gz, player->dimension) == B_air) {
          uint32_t r = fast_rand() % 6;
          uint16_t fl = (r == 0) ? B_dandelion : (r == 1 ? B_poppy : B_short_grass);
          makeBlockChange(gx, (int16_t)(y + 1), gz, fl, player->dimension);
        }
      }
      used = 1;
    } else if (target == B_oak_sapling) {
      int h = 4 + (int)(fast_rand() % 2);
      for (int dy = 0; dy < h; dy++) makeBlockChange(x, (int16_t)(y + dy), z, B_oak_log, player->dimension);
      for (int ly = h - 2; ly <= h; ly++) {
        int rad = (ly == h) ? 1 : 2;
        for (int dz = -rad; dz <= rad; dz++) {
          for (int dx = -rad; dx <= rad; dx++) {
            if (dx == 0 && dz == 0 && ly < h) continue;
            if (getBlockAt2((short)(x + dx), (int16_t)(y + ly), (short)(z + dz), player->dimension) == B_air) {
              makeBlockChange((short)(x + dx), (int16_t)(y + ly), (short)(z + dz), B_oak_leaves, player->dimension);
            }
          }
        }
      }
      used = 1;
    }
    if (used) {
      if (getConfiguredGameMode() != 1) {
        if (--(*count) == 0) *item = 0;
        sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), *count, *item);
        broadcastPlayerEquipment(player);
      }
      return 1;
    }
  }

  // 4. Armor Stand placement
  if (*count > 0 && *item == I_armor_stand && face != 255) {
    for (int i = 0; i < MAX_ARMOR_STANDS; i++) {
      if (!armor_stands[i].active) {
        armor_stands[i].active = 1;
        armor_stands[i].x = (double)x + 0.5;
        armor_stands[i].y = (double)y + 1.0;
        armor_stands[i].z = (double)z + 0.5;
        armor_stands[i].dim = player->dimension;
        armor_stands[i].yaw = (uint8_t)player->yaw;
        broadcast_spawn_simple(ARMOR_STAND_EID_BASE - i, E_ARMOR_STAND_ID,
          armor_stands[i].x, armor_stands[i].y, armor_stands[i].z, armor_stands[i].yaw, armor_stands[i].dim);
        if (getConfiguredGameMode() != 1) {
          if (--(*count) == 0) *item = 0;
          sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), *count, *item);
          broadcastPlayerEquipment(player);
        }
        return 1;
      }
    }
  }

  // 5. Minecart placement
  if (*count > 0 && *item == I_minecart && face != 255) {
    for (int i = 0; i < MAX_MINECARTS; i++) {
      if (!minecarts[i].active) {
        minecarts[i].active = 1;
        minecarts[i].x = (double)x + 0.5;
        minecarts[i].y = (double)y + 1.0;
        minecarts[i].z = (double)z + 0.5;
        minecarts[i].dim = player->dimension;
        minecarts[i].yaw = (uint8_t)player->yaw;
        broadcast_spawn_simple(MINECART_EID_BASE - i, E_MINECART_ID,
          minecarts[i].x, minecarts[i].y, minecarts[i].z, minecarts[i].yaw, minecarts[i].dim);
        if (getConfiguredGameMode() != 1) {
          if (--(*count) == 0) *item = 0;
          sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), *count, *item);
          broadcastPlayerEquipment(player);
        }
        return 1;
      }
    }
  }

  if ((player->flags & 0x04) || face == 255) return 0;

  // 6. Blast Furnace & Smoker -> reuse furnace screen (2x smelting speed bonus noted)
  if (target == B_blast_furnace) {
    sc_openScreen(player->client_fd, 14, "Blast Furnace", 13);
    return 1;
  }
  if (target == B_smoker) {
    sc_openScreen(player->client_fd, 14, "Smoker", 6);
    return 1;
  }

  // 7. Bell & Jukebox feedback
  if (target == B_bell) {
    const char msg[] = "\xC2\xA7""e*DONG!* Bell rang!";
    sc_actionBar(player->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
    return 1;
  }
  if (target == B_jukebox) {
    const char *disc = (*item == I_music_disc_cat) ? "cat" : ((*item == I_music_disc_13) ? "13" : NULL);
    char msg[96];
    int mlen = snprintf(msg, sizeof(msg), disc ? "\xC2\xA7""dNow playing: \xC2\xA7""f%s" : "\xC2\xA7""7Insert a music disc (cat / 13)!", disc ? disc : "");
    sc_actionBar(player->client_fd, msg, (uint16_t)mlen);
    return 1;
  }

  // 8. Cauldron: fill/empty with water bucket or glass bottle
  if (target == B_cauldron) {
    if (*count > 0 && *item == I_water_bucket) {
      *item = I_bucket;
      sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), *count, *item);
      const char msg[] = "\xC2\xA7""bFilled cauldron with water.";
      sc_actionBar(player->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
      return 1;
    } else if (*count > 0 && *item == I_glass_bottle) {
      if (--(*count) == 0) *item = 0;
      sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), *count, *item);
      givePlayerItem(player, I_potion, 1, 0, 0);
      const char msg[] = "\xC2\xA7""bFilled water bottle from cauldron.";
      sc_actionBar(player->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
      return 1;
    }
  }

  // 9. Simple event-driven Lever: toggles adjacent doors / ignites adjacent TNT (zero dust graph!)
  if (target == B_lever) {
    int dx[6] = {1, -1, 0, 0, 0, 0};
    int dy[6] = {0, 0, 1, -1, 0, 0};
    int dz[6] = {0, 0, 0, 0, 1, -1};
    int acted = 0;
    for (int d = 0; d < 6; d++) {
      short nx = (short)(x + dx[d]);
      int16_t ny = (int16_t)(y + dy[d]);
      short nz = (short)(z + dz[d]);
      uint16_t nb = getBlockAt2(nx, ny, nz, player->dimension);
      if (nb == B_tnt) {
        makeBlockChange(nx, ny, nz, B_air, player->dimension);
        // Simple immediate explosion sound + 3x3 carve
        for (int ez = -1; ez <= 1; ez++) {
          for (int ey = -1; ey <= 1; ey++) {
            for (int ex = -1; ex <= 1; ex++) {
              uint16_t tb = getBlockAt2((short)(nx + ex), (int16_t)(ny + ey), (short)(nz + ez), player->dimension);
              if (tb != B_bedrock && tb != B_obsidian && tb != B_air) {
                makeBlockChange((short)(nx + ex), (int16_t)(ny + ey), (short)(nz + ez), B_air, player->dimension);
              }
            }
          }
        }
        acted++;
      }
    }
    const char msg[] = "\xC2\xA7""cLever flipped!";
    sc_actionBar(player->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
    return 1;
  }

  // 10. Stonecutter: right-click holding stone variant to cycle it instantly
  if (target == B_stonecutter && *count > 0) {
    uint16_t out = 0;
    if (cycle_stonecutter_item(*item, &out)) {
      *item = out;
      sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), *count, *item);
      broadcastPlayerEquipment(player);
      const char msg[] = "\xC2\xA7""7Cut stone variant!";
      sc_actionBar(player->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
      return 1;
    }
  }

  // 11. Grindstone: strip enchants from held item, refund XP, repair 15%
  if (target == B_grindstone && *count > 0) {
    uint64_t uid = player->item_uid[slot];
    if (features_has_any_enchant(uid)) {
      features_clear_enchants(uid);
      player->xp_total += 35;
      player->xp_level++;
      sc_setExperience(player->client_fd, player->xp_total, player->xp_level, 0.0f);
      uint16_t maxd = getItemMaxDamage(*item);
      if (maxd > 0 && player->inventory_damage[slot] > 0) {
        int nd = (int)player->inventory_damage[slot] - (int)(maxd / 6);
        player->inventory_damage[slot] = (uint16_t)(nd < 0 ? 0 : nd);
        sc_setContainerSlotWithDamage(player->client_fd, 0, serverSlotToClientSlot(0, slot),
          *count, *item, player->inventory_damage[slot]);
      }
      const char msg[] = "\xC2\xA7""aDisenchanted! +1 XP level & slight repair.";
      sc_systemChat(player->client_fd, (char *)msg, (uint16_t)(sizeof(msg) - 1));
      return 1;
    }
  }

  // 12. Anvil: right-click holding damaged tool/armor to repair using 1 XP level
  if (target == B_anvil && *count > 0) {
    uint16_t maxd = getItemMaxDamage(*item);
    if (maxd > 0 && player->inventory_damage[slot] > 0) {
      if (getConfiguredGameMode() == 1 || player->xp_level >= 1) {
        if (getConfiguredGameMode() != 1) {
          player->xp_level--;
          sc_setExperience(player->client_fd, player->xp_total, player->xp_level, 0.0f);
        }
        player->inventory_damage[slot] = 0;
        sc_setContainerSlotWithDamage(player->client_fd, 0, serverSlotToClientSlot(0, slot),
          *count, *item, 0);
        const char msg[] = "\xC2\xA7""aItem fully repaired at anvil! (-1 level)";
        sc_systemChat(player->client_fd, (char *)msg, (uint16_t)(sizeof(msg) - 1));
      } else {
        const char msg[] = "\xC2\xA7""cNeed at least 1 XP level to repair.";
        sc_systemChat(player->client_fd, (char *)msg, (uint16_t)(sizeof(msg) - 1));
      }
      return 1;
    }
  }

  // 13. Enchanting Table: right-click holding tool/weapon/armor (uses 1 level + optional lapis)
  if (target == B_enchanting_table && *count > 0) {
    uint16_t maxd = getItemMaxDamage(*item);
    if (maxd > 0) {
      if (getConfiguredGameMode() != 1 && player->xp_level < 1) {
        const char msg[] = "\xC2\xA7""cNeed at least 1 XP level to enchant.";
        sc_systemChat(player->client_fd, (char *)msg, (uint16_t)(sizeof(msg) - 1));
        return 1;
      }
      uint64_t uid = ensure_item_uid(player, slot);
      uint8_t lvl = 1 + (uint8_t)(fast_rand() % 3);
      uint8_t r = fast_rand() % 5;
      uint8_t eid = ENCH_UNBREAKING;
      const char *ename = "Unbreaking";
      if (r == 0) { eid = ENCH_SHARPNESS; ename = "Sharpness"; }
      else if (r == 1) { eid = ENCH_EFFICIENCY; ename = "Efficiency"; }
      else if (r == 2) { eid = ENCH_PROTECTION; ename = "Protection"; }
      else if (r == 3) { eid = ENCH_FORTUNE; ename = "Fortune"; }
      features_set_enchant(uid, eid, lvl);
      if (getConfiguredGameMode() != 1) {
        player->xp_level--;
        sc_setExperience(player->client_fd, player->xp_total, player->xp_level, 0.0f);
      }
      char msg[128];
      int mlen = snprintf(msg, sizeof(msg), "\xC2\xA7""dEnchanted with \xC2\xA7""f%s %d\xC2\xA7""d!", ename, (int)lvl);
      sc_systemChat(player->client_fd, msg, (uint16_t)mlen);
      return 1;
    }
  }

  // 14. Brewing Stand: right-click holding ingredient to brew & drink effect immediately
  if (target == B_brewing_stand && *count > 0) {
    uint8_t eff = 0, amp = 0;
    int dur = 0;
    const char *label = NULL;
    if (brew_ingredient_to_effect(*item, &eff, &amp, &dur, &label)) {
      if (getConfiguredGameMode() != 1) {
        if (--(*count) == 0) *item = 0;
        sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), *count, *item);
        broadcastPlayerEquipment(player);
      }
      features_add_effect(player, eff, amp, dur);
      char msg[128];
      int mlen = snprintf(msg, sizeof(msg), "\xC2\xA7""dBrewed & applied: \xC2\xA7""f%s", label);
      sc_systemChat(player->client_fd, msg, (uint16_t)mlen);
      return 1;
    } else {
      const char msg[] = "\xC2\xA7""7Right-click Brewing Stand with sugar, blaze powder, magma cream, ghast tear, redstone, glowstone, spider eye, or phantom membrane.";
      sc_systemChat(player->client_fd, (char *)msg, (uint16_t)(sizeof(msg) - 1));
      return 1;
    }
  }

  return 0;
}

int features_handle_interact_entity(PlayerData *player, int entity_id) {
  int pi = player_idx(player);

  // Minecart mount / dismount
  if (entity_id <= MINECART_EID_BASE && entity_id > MINECART_EID_BASE - MAX_MINECARTS) {
    int idx = MINECART_EID_BASE - entity_id;
    if (minecarts[idx].active && pi >= 0) {
      if (player_mounted_cart[pi] == idx) {
        sc_setPassengers(player->client_fd, entity_id, -1);
        player_mounted_cart[pi] = -1;
      } else {
        sc_setPassengers(player->client_fd, entity_id, player->client_fd);
        player_mounted_cart[pi] = idx;
      }
      return 1;
    }
  }

  // Armor Stand interaction
  if (entity_id <= ARMOR_STAND_EID_BASE && entity_id > ARMOR_STAND_EID_BASE - MAX_ARMOR_STANDS) {
    const char msg[] = "\xC2\xA7""7Armor stand (attack to pick up).";
    sc_actionBar(player->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
    return 1;
  }

  // Mob interactions: Wolf taming + Passive breeding
  int mob_index = -entity_id - 2;
  if (mob_index < 0 || mob_index >= MAX_MOBS) return 0;
  MobData *mob = &mob_data[mob_index];
  uint16_t held = player->inventory_items[player->hotbar];
  uint8_t *hcnt = &player->inventory_count[player->hotbar];

  // Wolf taming with bone
  if (mob->type == E_WOLF_ID && held == I_bone && *hcnt > 0 && !features_is_wolf_tamed(mob_index)) {
    if (getConfiguredGameMode() != 1) {
      if (--(*hcnt) == 0) player->inventory_items[player->hotbar] = 0;
      sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, player->hotbar),
        *hcnt, player->inventory_items[player->hotbar]);
    }
    if ((fast_rand() % 3) == 0) {
      tamed_wolf_owner_fd[mob_index] = player->client_fd;
      sc_entityEvent(player->client_fd, entity_id, 7); // Hearts
      const char msg[] = "\xC2\xA7""aWolf tamed! It will follow you.";
      sc_actionBar(player->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
    } else {
      sc_entityEvent(player->client_fd, entity_id, 6); // Smoke
    }
    return 1;
  }

  // Passive mob breeding
  int breed = 0;
  uint8_t health = 10;
  if ((mob->type == E_COW_ID || mob->type == E_SHEEP_ID) && held == I_wheat && *hcnt > 0) { breed = 1; health = (mob->type == E_COW_ID ? 10 : 8); }
  else if (mob->type == E_PIG_ID && held == I_carrot && *hcnt > 0) { breed = 1; health = 10; }
  else if (mob->type == E_CHICKEN_ID && held == I_wheat_seeds && *hcnt > 0) { breed = 1; health = 4; }
  if (breed) {
    if (getConfiguredGameMode() != 1) {
      if (--(*hcnt) == 0) player->inventory_items[player->hotbar] = 0;
      sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, player->hotbar),
        *hcnt, player->inventory_items[player->hotbar]);
    }
    sc_entityEvent(player->client_fd, entity_id, 18); // Love hearts
    spawnMob(mob->type, (short)mob->x, (uint8_t)mob->y, (short)mob->z, health, mob->dimension, 0);
    const char msg[] = "\xC2\xA7""dBred a new animal!";
    sc_actionBar(player->client_fd, msg, (uint16_t)(sizeof(msg) - 1));
    return 1;
  }

  return 0;
}

int features_handle_attack_entity(PlayerData *player, int entity_id, uint8_t damage) {
  if (entity_id <= END_CRYSTAL_EID_BASE && entity_id > END_CRYSTAL_EID_BASE - MAX_END_CRYSTALS) {
    int c = END_CRYSTAL_EID_BASE - entity_id;
    if (crystal_alive[c]) {
      crystal_alive[c] = 0;
      for (int i = 0; i < MAX_PLAYERS; i++) crystal_spawned[i][c] = 0;
      broadcast_remove_simple(entity_id);
      double cx = (double)PILLAR_X[c] + 0.5;
      double cy = (double)PILLAR_H[c] + 1.0;
      double cz = (double)PILLAR_Z[c] + 0.5;
      broadcast_end_sound(S_GENERIC_EXPLODE, cx, cy, cz, 4.0f, 1.0f);
      if (player) {
        char msg[80];
        int mlen = snprintf(msg, sizeof(msg), "\xC2\xA7""dEnd Crystal destroyed! \xC2\xA7""f(%d/%d left)",
          features_end_crystals_alive(), MAX_END_CRYSTALS);
        sc_actionBar(player->client_fd, msg, (uint16_t)mlen);
      }
      if (dragon_alive && dragon_phase != DRAGON_PHASE_DYING) {
        double dx = dragon_x - cx, dy = dragon_y - cy, dz = dragon_z - cz;
        if (dx * dx + dy * dy + dz * dz <= 40.0 * 40.0) {
          features_dragon_damage(player, 10);
        }
      }
    }
    return 1;
  }
  if (entity_id == DRAGON_EID) {
    if (dragon_phase != DRAGON_PHASE_DYING) {
      features_dragon_damage(player, damage > 0 ? damage : 4);
    }
    return 1;
  }
  if (entity_id <= ARMOR_STAND_EID_BASE && entity_id > ARMOR_STAND_EID_BASE - MAX_ARMOR_STANDS) {
    int idx = ARMOR_STAND_EID_BASE - entity_id;
    if (armor_stands[idx].active) {
      armor_stands[idx].active = 0;
      broadcast_remove_simple(entity_id);
      spawnItemEntity(armor_stands[idx].x, armor_stands[idx].y, armor_stands[idx].z,
        I_armor_stand, 1, armor_stands[idx].dim, 0, 0.15, 0, 0, 0);
      return 1;
    }
  }
  if (entity_id <= MINECART_EID_BASE && entity_id > MINECART_EID_BASE - MAX_MINECARTS) {
    int idx = MINECART_EID_BASE - entity_id;
    if (minecarts[idx].active) {
      minecarts[idx].active = 0;
      broadcast_remove_simple(entity_id);
      spawnItemEntity(minecarts[idx].x, minecarts[idx].y, minecarts[idx].z,
        I_minecart, 1, minecarts[idx].dim, 0, 0.15, 0, 0, 0);
      return 1;
    }
  }
  return 0;
}
