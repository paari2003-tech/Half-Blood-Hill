// Code Conquest — mybot_v2
// Adaptive economic-and-defensive fleet bot.
//
// Protocol (verified against Engine/engine/game.hpp and the Bot API):
//   INIT ... END once, then TURN ... END each turn.
//   Answer: "<turn>;cmd;cmd;..."
//   No persistent userdata channel exists; this process keeps map/strategy memory.
//
// RULE #1: stdout is commands only. Debug goes to stderr.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
using namespace std;

enum { CARGO, DRILL, ARMOR, WEAPON, SENSOR, NUP };
enum Role { ROLE_SCOUT, ROLE_MINER, ROLE_CARRIER, ROLE_STANDARD };

static const int DX[4] = {0, 1, 0, -1};
static const int DY[4] = {-1, 0, 1, 0};
static const char DIRC[4] = {'N', 'E', 'S', 'W'};
static const char* UP_NAMES[NUP] = {"CARGO", "DRILL", "ARMOR", "WEAPON", "SENSOR"};

struct Rover {
    int id = 0, owner = 0, x = 0, y = 0, hp = 0, cargo = 0, stuck = 0;
    string cls;
};

struct PlayerInfo {
    int bank = 0, alive = 1, lvl[NUP] = {0, 0, 0, 0, 0};
};

struct Cluster {
    vector<int> cells;
    int ore = 0, cx = 0, cy = 0, dist_home = 0, enemies = 0, oil = 0, mines = 0;
    double score = 0;
};

struct Intent {
    char act = 0;          // M/X/A/T/R or 0
    int dir = -1;
    int target = -1;
    int amount = -1;
    int gx = -1, gy = -1;  // movement goal
    int prio = 0;
    bool retreat = false;
};

struct Bot {
    // ---- INIT / persistent ----
    int me = 0, P = 0, W = 0, H = 0, max_turns = 300, turn = 0;
    map<string, int> cfg;
    vector<pair<int, int>> vaults;
    pair<int, int> home{0, 0}, foe{0, 0};

    vector<char> tile;          // '?' '#' '.' '~' 'P' 'H'
    vector<int> ore, coins, last_seen;
    vector<int> scanned;        // 1 if we scanned or sensed this cell
    unordered_map<int, int> portal_to;
    unordered_map<int, pair<int, int>> last_enemy;  // id -> pos
    unordered_map<int, int> last_enemy_turn;
    unordered_map<int, int> miner_target;           // rover -> cell
    unordered_map<int, int> carrier_job;            // carrier -> miner id, -1 home
    unordered_map<int, int> last_dir;               // rover -> last successful step
    unordered_map<int, int> idle_turns;
    int last_scan_turn = -99;
    int spawned_total = 0;
    int primary_cluster_cell = -1;

    // ---- this turn ----
    vector<PlayerInfo> players;
    vector<Rover> mine, enemies;
    unordered_map<int, int> my_at;     // rover id -> index in mine
    set<int> occ_enemy, occ_friend;
    vector<Cluster> clusters;
    int bank = 0;
    bool endgame = false;
    bool vault_threat = false;
    int threat_level = 0;              // 0 none, 1 soon, 2 immediate

    int idx(int x, int y) const { return y * W + x; }
    bool inb(int x, int y) const { return x >= 0 && y >= 0 && x < W && y < H; }
    int manhattan(int x1, int y1, int x2, int y2) const { return abs(x1 - x2) + abs(y1 - y2); }
    int cfgv(const string& k, int d) const {
        auto it = cfg.find(k);
        return it == cfg.end() ? d : it->second;
    }

    static string next_line() {
        string s;
        if(!getline(cin, s)) exit(0);
        if(!s.empty() && s.back() == '\r') s.pop_back();
        return s;
    }
    static int header_count(const string& s) {
        auto p = s.find(' ');
        return p == string::npos ? 0 : stoi(s.substr(p + 1));
    }

    // ------------------------------------------------------------------ protocol
    void parse_game_state_init() {
        { istringstream in(next_line()); string kw; in >> kw >> me >> P >> W >> H >> max_turns; }
        int n = header_count(next_line());
        for(int i = 0; i < n; ++i) {
            istringstream in(next_line());
            string k; int v; in >> k >> v; cfg[k] = v;
        }
        n = header_count(next_line());
        vaults.assign(max(n, P), {0, 0});
        for(int i = 0; i < n; ++i) {
            istringstream in(next_line());
            int p, x, y; in >> p >> x >> y;
            if(p >= 0 && p < (int)vaults.size()) vaults[p] = {x, y};
        }
        while(next_line() != "END") {}
        home = vaults[me];
        foe = vaults[me == 0 && P > 1 ? 1 : 0];
        tile.assign(W * H, '?');
        ore.assign(W * H, 0);
        coins.assign(W * H, 0);
        last_seen.assign(W * H, -1);
        scanned.assign(W * H, 0);
    }

    void read_turn() {
        turn = header_count(next_line());
        int n = header_count(next_line());
        players.assign(max(n, P), {});
        for(int i = 0; i < n; ++i) {
            istringstream in(next_line());
            int q; in >> q;
            auto& p = players[q];
            in >> p.bank >> p.alive;
            for(int u = 0; u < NUP; ++u) in >> p.lvl[u];
        }
        mine.clear(); enemies.clear();
        n = header_count(next_line());
        for(int i = 0; i < n; ++i) {
            istringstream in(next_line());
            Rover r;
            in >> r.id >> r.owner >> r.x >> r.y >> r.hp >> r.cargo >> r.cls >> r.stuck;
            (r.owner == me ? mine : enemies).push_back(r);
        }
        n = header_count(next_line());
        vector<int> vis;
        vis.reserve(n);
        for(int i = 0; i < n; ++i) {
            istringstream in(next_line());
            int x, y, o, c; char t;
            in >> x >> y >> t >> o >> c;
            if(!inb(x, y)) continue;
            int id = idx(x, y);
            tile[id] = t;
            ore[id] = o;
            coins[id] = c;
            last_seen[id] = turn;
            vis.push_back(id);
        }
        n = header_count(next_line());
        for(int i = 0; i < n; ++i) {
            istringstream in(next_line());
            int ax, ay, bx, by; in >> ax >> ay >> bx >> by;
            if(inb(ax, ay) && inb(bx, by)) {
                portal_to[idx(ax, ay)] = idx(bx, by);
                portal_to[idx(bx, by)] = idx(ax, ay);
            }
        }
        n = header_count(next_line());
        for(int i = 0; i < n; ++i) cerr << "[turn " << turn << "] engine warning: " << next_line() << "\n";
        while(next_line() != "END") {}
        update_map_memory();
    }

    // ------------------------------------------------------------------ stats
    int lvl(int u) const { return players[me].lvl[u]; }
    int cls_pct(const string& cls, const string& key) const {
        if(cls == "STANDARD") return (key == "vision" || key == "sense") ? 0 : 100;
        string k = cls;
        for(char& c : k) c = char(tolower(c));
        return cfgv(k + "_" + key, (key == "vision" || key == "sense") ? 0 : 100);
    }
    int cargo_cap(const Rover& r) const {
        return (cfgv("base_cargo", 60) + cfgv("up_cargo", 30) * lvl(CARGO)) * cls_pct(r.cls, "cargo") / 100;
    }
    int mine_rate(const Rover& r) const {
        return (cfgv("base_mine", 10) + cfgv("up_mine", 5) * lvl(DRILL)) * cls_pct(r.cls, "mine") / 100;
    }
    int attack_of(const Rover& r) const {
        return (cfgv("base_attack", 20) + cfgv("up_attack", 10) * lvl(WEAPON)) * cls_pct(r.cls, "attack") / 100;
    }
    int vision_of(const Rover& r) const {
        return cfgv("base_vision", 4) + cfgv("up_vision", 1) * lvl(SENSOR) + cls_pct(r.cls, "vision");
    }
    int cost_of(const string& cls) const {
        if(cls == "MINER") return cfgv("miner_cost", 115);
        if(cls == "CARRIER") return cfgv("carrier_cost", 75);
        if(cls == "SCOUT") return cfgv("scout_cost", 70);
        return cfgv("spawn_cost", 100);
    }
    int up_cost(int next) const {
        if(next == 1) return cfgv("up_cost_1", 150);
        if(next == 2) return cfgv("up_cost_2", 300);
        return cfgv("up_cost_3", 600);
    }
    Role role_of(const Rover& r) const {
        if(r.cls == "SCOUT") return ROLE_SCOUT;
        if(r.cls == "MINER") return ROLE_MINER;
        if(r.cls == "CARRIER") return ROLE_CARRIER;
        return ROLE_STANDARD;
    }
    int count_cls(const string& cls) const {
        int n = 0; for(auto& r : mine) n += r.cls == cls; return n;
    }
    bool near_home(int x, int y) const {
        return manhattan(x, y, home.first, home.second) <= cfgv("deposit_range", 1);
    }
    bool in_turret(int x, int y, pair<int, int> v) const {
        return manhattan(x, y, v.first, v.second) <= cfgv("turret_range", 2);
    }

    // ------------------------------------------------------------------ memory
    void update_map_memory() {
        my_at.clear();
        occ_enemy.clear();
        occ_friend.clear();
        for(int i = 0; i < (int)mine.size(); ++i) {
            my_at[mine[i].id] = i;
            occ_friend.insert(idx(mine[i].x, mine[i].y));
        }
        set<int> seen_enemy;
        for(auto& e : enemies) {
            occ_enemy.insert(idx(e.x, e.y));
            last_enemy[e.id] = {e.x, e.y};
            last_enemy_turn[e.id] = turn;
            seen_enemy.insert(e.id);
        }
        // Drop stale enemy tracks so old ghosts do not freeze the fleet.
        for(auto it = last_enemy_turn.begin(); it != last_enemy_turn.end();) {
            if(turn - it->second > 8) {
                last_enemy.erase(it->first);
                it = last_enemy_turn.erase(it);
            } else ++it;
        }
        // Scout sensing: any currently visible H is a known mine and stays known.
        for(int i = 0; i < W * H; ++i) if(tile[i] == 'H') scanned[i] = 1;
        bank = players[me].bank;
    }

    int enemy_near(int x, int y, int r) const {
        int best = 99;
        for(auto& e : enemies) best = min(best, manhattan(x, y, e.x, e.y));
        for(auto& kv : last_enemy) {
            if(turn - last_enemy_turn.at(kv.first) > 6) continue;
            best = min(best, manhattan(x, y, kv.second.first, kv.second.second));
        }
        return best <= r ? best : 99;
    }

    // ------------------------------------------------------------------ pathfinding
    bool known_mine(int x, int y) const { return inb(x, y) && tile[idx(x, y)] == 'H'; }
    bool rock(int x, int y) const { return !inb(x, y) || tile[idx(x, y)] == '#'; }

    int terrain_cost(int x, int y, bool allow_unknown_portal) const {
        if(!inb(x, y) || tile[idx(x, y)] == '#') return 100000;
        if(tile[idx(x, y)] == 'H') return 100000;
        int c = 1;
        if(tile[idx(x, y)] == '?') c += 3;
        if(tile[idx(x, y)] == '~') c += 2;          // entering oil costs the next move
        if(tile[idx(x, y)] == 'P' && !portal_to.count(idx(x, y)) && !allow_unknown_portal) c += 12;
        if(occ_enemy.count(idx(x, y))) c += 20;
        int ed = enemy_near(x, y, 2);
        if(ed <= 1) c += 8;
        else if(ed == 2) c += 3;
        return c;
    }

    // Dijkstra first step. Goal cells may be occupied by the mover.
    template<class Goal>
    int dijkstra_step(int sx, int sy, Goal goal, int self_id, bool cautious) const {
        if(goal(sx, sy)) return -1;
        const int N = W * H;
        vector<int> dist(N, 1e9), first(N, -2);
        using Node = pair<int, int>;
        priority_queue<Node, vector<Node>, greater<Node>> pq;
        int s = idx(sx, sy);
        dist[s] = 0; first[s] = -1;
        pq.push({0, s});
        int best_goal = -1, best_d = 1e9;
        while(!pq.empty()) {
            auto [d, c] = pq.top(); pq.pop();
            if(d != dist[c]) continue;
            int x = c % W, y = c / W;
            if(c != s && goal(x, y) && d < best_d) { best_d = d; best_goal = c; }
            auto relax = [&](int nx, int ny, int extra_first) {
                if(!inb(nx, ny) || rock(nx, ny) || known_mine(nx, ny)) return;
                int nid = idx(nx, ny);
                int step = terrain_cost(nx, ny, !cautious);
                if(!cautious) {
                    // still avoid walking onto a currently visible enemy
                    if(occ_enemy.count(nid)) step += 8;
                }
                int nd = d + step;
                if(nd < dist[nid]) {
                    dist[nid] = nd;
                    first[nid] = (first[c] == -1 ? extra_first : first[c]);
                    pq.push({nd, nid});
                }
            };
            for(int k = 0; k < 4; ++k) relax(x + DX[k], y + DY[k], k);
            auto pit = portal_to.find(c);
            if(pit != portal_to.end() && c != s) {
                int p = pit->second;
                relax(p % W, p / W, first[c] == -1 ? 0 : first[c]);
            }
        }
        if(best_goal < 0) return -1;
        return first[best_goal];
    }

    int dist_est(int x, int y, int tx, int ty) const { return manhattan(x, y, tx, ty); }

    int home_dist(int x, int y) const { return manhattan(x, y, home.first, home.second); }

    // ------------------------------------------------------------------ ore / economy
    void evaluate_ore_targets() {
        clusters.clear();
        vector<char> used(W * H, 0);
        for(int i = 0; i < W * H; ++i) {
            if(used[i] || ore[i] <= 0) continue;
            if(tile[i] == '#' || tile[i] == 'H') continue;
            Cluster cl;
            deque<int> q{i}; used[i] = 1;
            long sx = 0, sy = 0;
            while(!q.empty()) {
                int c = q.front(); q.pop_front();
                cl.cells.push_back(c);
                cl.ore += ore[c];
                int x = c % W, y = c / W;
                sx += x; sy += y;
                if(tile[c] == '~') cl.oil++;
                for(int dy = -3; dy <= 3; ++dy) for(int dx = -3; dx <= 3; ++dx) {
                    int nx = x + dx, ny = y + dy;
                    if(!inb(nx, ny)) continue;
                    int nid = idx(nx, ny);
                    if(tile[nid] == 'H') cl.mines++;
                    if(used[nid] || ore[nid] <= 0) continue;
                    if(abs(dx) + abs(dy) > 3) continue;
                    used[nid] = 1;
                    q.push_back(nid);
                }
            }
            if(cl.cells.empty()) continue;
            cl.cx = int(sx / (int)cl.cells.size());
            cl.cy = int(sy / (int)cl.cells.size());
            cl.dist_home = home_dist(cl.cx, cl.cy);
            for(auto& e : enemies) if(manhattan(e.x, e.y, cl.cx, cl.cy) <= 7) cl.enemies++;
            int remain = max_turns - turn;
            double haul = max(1, cl.dist_home);
            double deposit_frac = remain > haul + 4 ? 1.0 : max(0.0, (remain - 3) / (haul + 4.0));
            cl.score = cl.ore * deposit_frac
                       - 6.0 * cl.dist_home
                       - 40.0 * cl.enemies
                       - 8.0 * cl.oil
                       - 20.0 * cl.mines
                       + (manhattan(cl.cx, cl.cy, W / 2, H / 2) <= 6 ? 80.0 : 0.0);
            clusters.push_back(cl);
        }
        sort(clusters.begin(), clusters.end(), [](const Cluster& a, const Cluster& b) { return a.score > b.score; });
        if(!clusters.empty()) primary_cluster_cell = clusters[0].cells[0];
    }

    int calculate_mining_priority_cell(int miner_id) {
        // Prefer a still-valid previous assignment so miners do not jitter.
        auto it = miner_target.find(miner_id);
        if(it != miner_target.end() && ore[it->second] > 0 && tile[it->second] != 'H') return it->second;

        const Cluster* best = nullptr;
        for(auto& cl : clusters) {
            if(cl.ore <= 0) continue;
            best = &cl; break;
        }
        if(!best) return -1;

        // Opening: stay on the home field until the first miner+carrier exist.
        if(count_cls("MINER") == 0 || (count_cls("CARRIER") == 0 && bank < cost_of("CARRIER") + 20)) {
            const Cluster* home_cl = nullptr;
            int hd = 1e9;
            for(auto& cl : clusters) {
                if(cl.dist_home < hd) { hd = cl.dist_home; home_cl = &cl; }
            }
            if(home_cl && home_cl->ore > 0 && hd <= 10) best = home_cl;
        }

        int chosen = -1, bestv = -1e9;
        set<int> taken;
        for(auto& kv : miner_target) if(kv.first != miner_id) taken.insert(kv.second);
        for(int c : best->cells) {
            if(ore[c] <= 0 || taken.count(c)) continue;
            int x = c % W, y = c / W;
            int v = ore[c] * 3 - home_dist(x, y) - (tile[c] == '~' ? 25 : 0) - enemy_near(x, y, 4) * 8;
            if(v > bestv) { bestv = v; chosen = c; }
        }
        if(chosen < 0) {
            for(auto& cl : clusters) for(int c : cl.cells) if(ore[c] > 0 && !taken.count(c)) { chosen = c; break; }
        }
        return chosen;
    }

    // Transport capacity: carriers deliver cap ore every ~2*distance turns.
    int calculate_transport_capacity(int field_dist) const {
        int cap = 0;
        int ncar = 0;
        for(auto& r : mine) if(r.cls == "CARRIER") { cap += cargo_cap(r); ncar++; }
        if(ncar == 0) return 0;
        int round_trip = max(4, 2 * max(1, field_dist) + 2);
        return cap / round_trip;   // ore per turn the haul loop can bank
    }

    int mining_throughput() const {
        int t = 0;
        for(auto& r : mine) t += mine_rate(r);
        return t;
    }

    int field_distance() const {
        if(clusters.empty()) return 8;
        return max(3, clusters[0].dist_home);
    }

    // ------------------------------------------------------------------ threats / combat
    void evaluate_enemy_threats() {
        threat_level = 0;
        vault_threat = false;
        for(auto& e : enemies) {
            if(home_dist(e.x, e.y) <= 8) vault_threat = true;
            for(auto& r : mine) {
                int d = manhattan(r.x, r.y, e.x, e.y);
                if(d <= cfgv("attack_range", 1)) threat_level = max(threat_level, 2);
                else if(d <= 4) threat_level = max(threat_level, 1);
            }
        }
        if(vault_threat) threat_level = max(threat_level, 1);
    }

    bool threatened(const Rover& r) const {
        int d = enemy_near(r.x, r.y, 5);
        if(d <= 2) return true;
        if(d <= 4 && (r.cls == "MINER" || r.cls == "CARRIER" || r.cls == "SCOUT") && r.cargo > 0) return true;
        if(r.cls == "SCOUT" && d <= 5) return true;
        return false;
    }

    // Attacks resolve from start-of-turn tiles, so this uses current positions.
    void handle_combat(vector<Intent>& intent) {
        vector<int> attackers;
        for(int i = 0; i < (int)mine.size(); ++i) {
            auto& r = mine[i];
            bool adj = false;
            for(auto& e : enemies) if(manhattan(r.x, r.y, e.x, e.y) <= cfgv("attack_range", 1)) adj = true;
            if(!adj) continue;
            Role role = role_of(r);
            // Scouts never stay to trade. Workers fight only if they cannot usefully retreat
            // this turn is already lost to incoming fire, but attacking wastes a mine/haul action.
            if(role == ROLE_STANDARD) attackers.push_back(i);
            else if(role != ROLE_SCOUT && r.hp <= attack_of(r) * 0 + 15) {
                // critically wounded workers still swing if a kill is available
                attackers.push_back(i);
            }
        }
        if(attackers.empty() || enemies.empty()) return;

        vector<int> hp(enemies.size());
        for(int i = 0; i < (int)enemies.size(); ++i) hp[i] = enemies[i].hp;
        vector<int> assigned(attackers.size(), -1);

        auto target_score = [&](int ei) {
            auto& e = enemies[ei];
            int s = 0;
            s += e.cargo * 3;
            if(e.cls == "CARRIER") s += 80;
            if(e.cls == "MINER") s += 60;
            if(e.cls == "SCOUT") s += 20;
            s += max(0, 80 - e.hp);
            if(hp[ei] <= 20) s += 50;
            return s;
        };

        // Greedy: finish wounded / valuable enemies without wasting extra Standards.
        for(int pass = 0; pass < 2; ++pass) {
            vector<int> order(enemies.size());
            for(int i = 0; i < (int)order.size(); ++i) order[i] = i;
            sort(order.begin(), order.end(), [&](int a, int b) { return target_score(a) > target_score(b); });
            for(int ei : order) {
                if(hp[ei] <= 0) continue;
                for(int a = 0; a < (int)attackers.size(); ++a) {
                    if(assigned[a] >= 0) continue;
                    auto& r = mine[attackers[a]];
                    if(manhattan(r.x, r.y, enemies[ei].x, enemies[ei].y) > cfgv("attack_range", 1)) continue;
                    assigned[a] = ei;
                    hp[ei] -= attack_of(r);
                    if(hp[ei] <= 0) break;
                }
            }
        }
        for(int a = 0; a < (int)attackers.size(); ++a) {
            int i = attackers[a];
            int ei = assigned[a];
            if(ei < 0) {
                // still shoot the nearest adjacent enemy rather than idle in melee
                int best = -1, bd = 99;
                for(int k = 0; k < (int)enemies.size(); ++k) {
                    int d = manhattan(mine[i].x, mine[i].y, enemies[k].x, enemies[k].y);
                    if(d <= cfgv("attack_range", 1) && d < bd) { bd = d; best = k; }
                }
                ei = best;
            }
            if(ei < 0) continue;
            intent[i].act = 'A';
            intent[i].target = enemies[ei].id;
        }
    }

    // ------------------------------------------------------------------ spawn / upgrades / endgame
    void handle_endgame() {
        int remain = max_turns - turn;
        int typical = field_distance();
        // Conservative bank deadline: haul home plus a deposit turn.
        endgame = remain <= max(20, typical + 8) || turn >= max_turns - 50;
        if(remain <= typical + 3) endgame = true;
    }

    string choose_spawn() {
        if((int)mine.size() >= cfgv("max_rovers", 40)) return "";
        if(endgame && !mine.empty()) return "";
        int nM = count_cls("MINER"), nC = count_cls("CARRIER"), nS = count_cls("SCOUT"), nT = count_cls("STANDARD");
        int dist = field_distance();
        int mine_tp = max(10, nM * 20 + (nM == 0 ? 10 : 0));
        int haul = calculate_transport_capacity(dist);
        int reserve = vault_threat ? 100 : 40;
        if(threat_level >= 2) reserve = 120;

        auto can = [&](const string& cls) { return bank >= cost_of(cls) + (cls == "STANDARD" ? 0 : 0) && bank - cost_of(cls) >= (endgame ? 0 : 0); };

        // Opening: bank the nearby field with the starting Standards, then buy a Miner.
        // A Carrier cannot mine, so never buy one before the first Miner exists.
        if(nM == 0) {
            if(bank >= cost_of("MINER")) return "MINER";
            return "";
        }
        if(nC == 0 && bank >= cost_of("CARRIER")) return "CARRIER";
        if(nS == 0 && nC >= 1 && bank >= cost_of("SCOUT") + 40) return "SCOUT";

        bool transport_bound = haul + 4 < mine_tp;
        bool enemy_pressure = threat_level >= 1 || vault_threat;
        int want_std = enemy_pressure ? min(4, 1 + nM / 2) : (nM >= 2 ? 1 : 0);
        int want_car = max(1, (mine_tp * max(4, 2 * dist) + 179) / 180);
        want_car = min(want_car, nM * 2 + 1);
        int want_min = 2;
        if(!transport_bound && clusters.size() && clusters[0].ore > 800) want_min = 3;
        if(clusters.size() >= 2 && nC >= 3 && !enemy_pressure) want_min = 4;

        if(enemy_pressure && nT < want_std && bank >= cost_of("STANDARD") + 20) return "STANDARD";
        if(nC > nM + 2) {
            if(nM < want_min && bank >= cost_of("MINER") + 20) return "MINER";
        }
        if(transport_bound && nC < nM + 2 && bank >= cost_of("CARRIER") + reserve / 2) return "CARRIER";
        if(nM < want_min && haul + 8 >= (nM + 1) * 12 && bank >= cost_of("MINER") + reserve) return "MINER";
        if(nC < min(want_car, nM + 2) && bank >= cost_of("CARRIER") + 25) return "CARRIER";
        if(nS < 1 && bank >= cost_of("SCOUT") + reserve) return "SCOUT";
        if(nM >= 2 && nT < 1 && bank >= cost_of("STANDARD") + 80 && turn > 25) return "STANDARD";
        // Second mining group once the first loop is funded.
        if(nM >= 3 && nC >= 3 && clusters.size() >= 2 && bank >= cost_of("MINER") + cost_of("CARRIER") + 80)
            return nM <= nC ? "MINER" : "CARRIER";
        return "";
    }

    string choose_upgrade() {
        if(endgame) return "";
        if(lvl(CARGO) >= cfgv("max_level", 3) && lvl(DRILL) >= cfgv("max_level", 3)) return "";
        int remain = max_turns - turn;
        if(remain < 40) return "";
        int nC = count_cls("CARRIER"), nM = count_cls("MINER");
        int dist = field_distance();
        int haul = calculate_transport_capacity(dist);
        int mine_tp = mining_throughput();
        bool miners_full = false;
        for(auto& r : mine) if(r.cls == "MINER" && r.cargo >= cargo_cap(r) - 5) miners_full = true;

        // CARGO is worth more when hauling is the bottleneck: carriers get +90 per level.
        if(nC >= 1 && (haul < mine_tp || miners_full) && lvl(CARGO) < cfgv("max_level", 3)) {
            int c = up_cost(lvl(CARGO) + 1);
            int gain_trips = remain / max(4, 2 * dist);
            int extra = nC * 90 * max(1, gain_trips / 2);
            if(bank >= c + 80 && extra > c) return "CARGO";
        }
        if(nM >= 2 && lvl(DRILL) < cfgv("max_level", 3) && remain > 55) {
            int c = up_cost(lvl(DRILL) + 1);
            // Miner drill is +10 ore/turn per level; buy it once two miners are working.
            if(bank >= c + 70) return "DRILL";
        }
        return "";
    }

    bool vault_occupied() const {
        for(auto& r : mine) if(r.x == home.first && r.y == home.second) return true;
        for(auto& e : enemies) if(e.x == home.first && e.y == home.second) return true;
        return false;
    }

    // ------------------------------------------------------------------ goals
    pair<int, int> explore_goal(const Rover& r) const {
        int best = -1e9, bx = r.x, by = r.y;
        int cx = W / 2, cy = H / 2;
        for(int y = 0; y < H; ++y) for(int x = 0; x < W; ++x) {
            if(rock(x, y) || known_mine(x, y)) continue;
            int id = idx(x, y);
            int unknown = 0;
            for(int k = 0; k < 4; ++k) {
                int nx = x + DX[k], ny = y + DY[k];
                if(inb(nx, ny) && tile[idx(nx, ny)] == '?') unknown++;
            }
            if(tile[id] != '?' && unknown == 0) continue;
            int s = unknown * 20 - manhattan(r.x, r.y, x, y);
            s -= manhattan(x, y, cx, cy);                 // push toward the contested centre
            s -= enemy_near(x, y, 6) <= 6 ? 40 : 0;
            if(tile[id] == '~') s -= 8;
            if(s > best) { best = s; bx = x; by = y; }
        }
        return {bx, by};
    }

    pair<int, int> defend_post(const Rover& r) const {
        // Stand between the nearest enemy and our closest worker / vault.
        int tx = home.first, ty = home.second;
        int bestw = 1e9;
        for(auto& w : mine) {
            if(w.cls != "MINER" && w.cls != "CARRIER") continue;
            int d = home_dist(w.x, w.y);
            if(d < bestw) { bestw = d; tx = w.x; ty = w.y; }
        }
        int ex = foe.first, ey = foe.second, ed = 1e9;
        for(auto& e : enemies) {
            int d = manhattan(r.x, r.y, e.x, e.y);
            if(d < ed) { ed = d; ex = e.x; ey = e.y; }
        }
        if(enemies.empty()) {
            for(auto& kv : last_enemy) {
                ex = kv.second.first; ey = kv.second.second; break;
            }
        }
        int px = (tx + ex) / 2, py = (ty + ey) / 2;
        if(vault_threat) {
            // Prefer fighting inside turret range rather than chasing into the centre.
            px = home.first + (ex > home.first ? 2 : ex < home.first ? -2 : 0);
            py = home.second + (ey > home.second ? 2 : ey < home.second ? -2 : 0);
        }
        px = max(0, min(W - 1, px));
        py = max(0, min(H - 1, py));
        return {px, py};
    }

    void assign_rover_roles_and_goals(vector<Intent>& intent) {
        miner_target_cleanup();
        // Assign miners first so carriers have someone to serve.
        vector<int> miners, carriers;
        for(int i = 0; i < (int)mine.size(); ++i) {
            if(mine[i].cls == "MINER" || mine[i].cls == "STANDARD") miners.push_back(i);
            if(mine[i].cls == "CARRIER") carriers.push_back(i);
        }
        for(int i : miners) {
            int cell = calculate_mining_priority_cell(mine[i].id);
            if(cell >= 0) miner_target[mine[i].id] = cell;
        }

        // Carrier rotation: collectors go to a loaded miner; haulers go home.
        vector<int> needy;
        for(int i : miners) if(mine[i].cargo > 0) needy.push_back(mine[i].id);
        sort(needy.begin(), needy.end(), [&](int a, int b) {
            return mine[my_at[a]].cargo > mine[my_at[b]].cargo;
        });
        set<int> claimed_miner;
        for(int i : carriers) {
            auto& r = mine[i];
            int cap = cargo_cap(r);
            bool haul = r.cargo >= max(60, cap / 2) || (endgame && r.cargo > 0) || (threat_level >= 1 && r.cargo >= 20);
            if(haul) { carrier_job[r.id] = -1; continue; }
            int pick = -1, bd = 1e9;
            for(int mid : needy) {
                if(claimed_miner.count(mid) && needy.size() >= (int)carriers.size()) continue;
                auto& m = mine[my_at[mid]];
                int d = manhattan(r.x, r.y, m.x, m.y);
                if(d < bd) { bd = d; pick = mid; }
            }
            if(pick < 0 && !miners.empty()) pick = mine[miners[0]].id;
            carrier_job[r.id] = pick;
            if(pick >= 0) claimed_miner.insert(pick);
        }

        for(int i = 0; i < (int)mine.size(); ++i) {
            auto& r = mine[i];
            Intent& in = intent[i];
            Role role = role_of(r);
            bool threat = threatened(r);
            in.retreat = threat && role != ROLE_STANDARD;

            int remain = max_turns - turn;
            if(r.cargo > 0 && remain <= home_dist(r.x, r.y) + 6) {
                in.gx = home.first; in.gy = home.second; in.prio = 99; in.retreat = true; continue;
            }
            if(endgame && r.cargo > 0) {
                in.gx = home.first; in.gy = home.second; in.prio = 90; continue;
            }
            if(in.retreat) {
                in.gx = home.first; in.gy = home.second; in.prio = 95; continue;
            }
            // Empty rovers must not sit in the deposit ring and jam loaded haulers.
            if(r.cargo == 0 && near_home(r.x, r.y) && role != ROLE_SCOUT) {
                in.prio = 88;
            }

            if(role == ROLE_SCOUT) {
                auto g = explore_goal(r);
                in.gx = g.first; in.gy = g.second; in.prio = 20;
            } else if(role == ROLE_CARRIER) {
                int job = carrier_job.count(r.id) ? carrier_job[r.id] : -1;
                if(job < 0 || r.cargo >= cargo_cap(r) - 5) {
                    in.gx = home.first; in.gy = home.second; in.prio = 70;
                } else if(my_at.count(job)) {
                    auto& m = mine[my_at[job]];
                    in.gx = m.x; in.gy = m.y; in.prio = 60;
                } else {
                    in.gx = home.first; in.gy = home.second; in.prio = 50;
                }
            } else if(r.cls == "MINER" || r.cls == "STANDARD") {
                int cap = cargo_cap(r);
                bool carrier_exists = count_cls("CARRIER") > 0;
                // Without a haul loop, cargo only scores after a trip to the vault.
                bool need_bank = r.cargo > 0 && (!carrier_exists || r.cargo >= cap);
                if(need_bank && (!carrier_exists ? r.cargo >= 20 || r.cargo >= cap / 2 : true)) {
                    in.gx = home.first; in.gy = home.second; in.prio = 65;
                } else if(r.cls == "STANDARD" && count_cls("MINER") > 0 && threat_level == 0 && ore[idx(r.x, r.y)] <= 0
                          && home_dist(r.x, r.y) > 8) {
                    auto g = defend_post(r);
                    in.gx = g.first; in.gy = g.second; in.prio = 30;
                } else {
                    int cell = miner_target.count(r.id) ? miner_target[r.id] : -1;
                    if(cell < 0) cell = calculate_mining_priority_cell(r.id);
                    if(cell >= 0) { miner_target[r.id] = cell; in.gx = cell % W; in.gy = cell / W; in.prio = 45; }
                    else if(r.cls == "STANDARD") {
                        auto g = defend_post(r); in.gx = g.first; in.gy = g.second; in.prio = 30;
                    } else {
                        auto g = explore_goal(r); in.gx = g.first; in.gy = g.second; in.prio = 15;
                    }
                }
            } else {
                auto g = defend_post(r);
                in.gx = g.first; in.gy = g.second; in.prio = threat_level ? 80 : 30;
            }
        }
    }

    void miner_target_cleanup() {
        set<int> alive;
        for(auto& r : mine) alive.insert(r.id);
        for(auto it = miner_target.begin(); it != miner_target.end();) {
            if(!alive.count(it->first) || ore[it->second] <= 0) it = miner_target.erase(it);
            else ++it;
        }
        for(auto it = carrier_job.begin(); it != carrier_job.end();) {
            if(!alive.count(it->first)) it = carrier_job.erase(it);
            else ++it;
        }
    }

    // ------------------------------------------------------------------ movement coordination
    bool dest_ok_static(int x, int y) const {
        return inb(x, y) && !rock(x, y) && !known_mine(x, y);
    }

    bool wants_move(const Rover& r, const Intent& in) const {
        if(r.stuck) return false;
        if(in.act && in.act != 'M') return false;
        if(in.gx < 0) return false;
        int job = (role_of(r) == ROLE_CARRIER && carrier_job.count(r.id)) ? carrier_job.at(r.id) : -2;
        if(role_of(r) == ROLE_CARRIER && job >= 0 && r.cargo < cargo_cap(r) / 2)
            return manhattan(r.x, r.y, in.gx, in.gy) > cfgv("transfer_range", 1);
        // Mine first. Hauling a nearly empty cargo every turn never fills the bank.
        if(!in.retreat && !endgame && mine_rate(r) > 0 && r.cargo < cargo_cap(r) && ore[idx(r.x, r.y)] > 0
           && (count_cls("CARRIER") > 0 || r.cargo < 20))
            return false;
        if(r.cargo > 0 && (endgame || in.retreat || role_of(r) == ROLE_CARRIER || count_cls("CARRIER") == 0 || r.cargo >= cargo_cap(r)))
            return !near_home(r.x, r.y);
        if(r.cargo == 0 && near_home(r.x, r.y)) return true;  // leave the deposit ring
        return !(r.x == in.gx && r.y == in.gy);
    }

    void coordinate_moves(vector<Intent>& intent, bool spawning) {
        int n = (int)mine.size();
        vector<int> order(n);
        for(int i = 0; i < n; ++i) {
            order[i] = i;
            // Loaded haulers and retreating workers move before empty escorts.
            if(mine[i].cargo > 0) intent[i].prio += 20;
            if(near_home(mine[i].x, mine[i].y) && mine[i].cargo == 0) intent[i].prio += 15;
        }
        sort(order.begin(), order.end(), [&](int a, int b) { return intent[a].prio > intent[b].prio; });

        vector<int> dir(n, -1);
        set<int> claimed;
        set<int> staying;
        for(int i = 0; i < n; ++i) staying.insert(idx(mine[i].x, mine[i].y));

        auto goal_of = [&](int i, int x, int y) {
            auto& r = mine[i];
            auto& in = intent[i];
            int job = (role_of(r) == ROLE_CARRIER && carrier_job.count(r.id)) ? carrier_job.at(r.id) : -2;
            if(role_of(r) == ROLE_CARRIER && job >= 0 && r.cargo < max(40, cargo_cap(r) / 3))
                return manhattan(x, y, in.gx, in.gy) <= cfgv("transfer_range", 1);
            if(r.cargo > 0 && (endgame || in.retreat || role_of(r) == ROLE_CARRIER ||
               (count_cls("CARRIER") == 0 && r.cargo >= 20) || r.cargo >= cargo_cap(r)))
                return near_home(x, y);
            if(r.cargo == 0 && near_home(r.x, r.y))
                return !near_home(x, y);
            return x == in.gx && y == in.gy;
        };

        auto legal = [&](int i, int k, bool allow_follow) {
            int nx = mine[i].x + DX[k], ny = mine[i].y + DY[k];
            if(!dest_ok_static(nx, ny) || occ_enemy.count(idx(nx, ny))) return false;
            if(spawning && nx == home.first && ny == home.second) return false;
            int cell = idx(nx, ny);
            if(claimed.count(cell)) return false;
            if(staying.count(cell) && !allow_follow) return false;
            return true;
        };

        for(int oi = 0; oi < n; ++oi) {
            int i = order[oi];
            auto& r = mine[i];
            if(!wants_move(r, intent[i])) continue;
            int pref = dijkstra_step(r.x, r.y, [&](int x, int y) { return goal_of(i, x, y); }, r.id, true);
            vector<int> cand;
            if(pref >= 0) cand.push_back(pref);
            for(int k = 0; k < 4; ++k) if(k != pref) cand.push_back(k);
            int chosen = -1;
            for(int pass = 0; pass < 2 && chosen < 0; ++pass) {
                for(int k : cand) {
                    // First pass refuses reverse steps so two blocked rovers do not oscillate.
                    if(pass == 0 && last_dir.count(r.id) && k == (last_dir[r.id] ^ 2) && idle_turns[r.id] < 2) continue;
                    if(!legal(i, k, false)) continue;
                    chosen = k;
                    break;
                }
            }
            if(chosen < 0) {
                idle_turns[r.id]++;
                continue;
            }
            int cell = idx(r.x + DX[chosen], r.y + DY[chosen]);
            dir[i] = chosen;
            claimed.insert(cell);
            staying.erase(idx(r.x, r.y));
            idle_turns[r.id] = 0;
            last_dir[r.id] = chosen;
        }

        if(spawning) {
            for(int i = 0; i < n; ++i) {
                if(mine[i].x != home.first || mine[i].y != home.second || dir[i] >= 0 || mine[i].stuck) continue;
                for(int k = 0; k < 4; ++k) {
                    if(!legal(i, k, false)) continue;
                    dir[i] = k;
                    claimed.insert(idx(home.first + DX[k], home.second + DY[k]));
                    break;
                }
            }
        }

        for(int i = 0; i < n; ++i) {
            if(dir[i] < 0) {
                if(intent[i].act == 'M') intent[i].act = 0;
                continue;
            }
            intent[i].act = 'M';
            intent[i].dir = dir[i];
        }
    }

    pair<int, int> predicted_pos(const Rover& r, const Intent& in) const {
        if(in.act == 'M' && in.dir >= 0 && !r.stuck) {
            int nx = r.x + DX[in.dir], ny = r.y + DY[in.dir];
            auto it = portal_to.find(idx(nx, ny));
            if(it != portal_to.end()) return {it->second % W, it->second / W};
            return {nx, ny};
        }
        return {r.x, r.y};
    }

    // Transfers happen after movement, so use predicted tiles.
    void handle_transfers(vector<Intent>& intent) {
        // A transfer is legal only if the two rovers are adjacent AFTER movement.
        // The miner stays put; a receiving carrier may step into range, but must not walk away.
        vector<pair<int, int>> pos(mine.size());
        for(int i = 0; i < (int)mine.size(); ++i) pos[i] = predicted_pos(mine[i], intent[i]);

        for(int i = 0; i < (int)mine.size(); ++i) {
            auto& r = mine[i];
            if(intent[i].act == 'A' || intent[i].act == 'R') continue;
            if(r.cargo <= 0 || r.cls == "CARRIER") continue;
            bool should = r.cargo >= 20 || r.cargo >= cargo_cap(r) / 2 || endgame || intent[i].retreat || r.cargo >= cargo_cap(r);
            if(!should) continue;

            int best = -1, room_best = 0;
            for(int j = 0; j < (int)mine.size(); ++j) {
                if(i == j || mine[j].cls != "CARRIER") continue;
                // Miner will stay to hand off, so use its current tile, not a cancelled move.
                auto cpos = pos[j];
                if(manhattan(r.x, r.y, cpos.first, cpos.second) > cfgv("transfer_range", 1)) continue;
                int room = cargo_cap(mine[j]) - mine[j].cargo;
                if(room > room_best) { room_best = room; best = j; }
            }
            if(best < 0 || room_best <= 0) continue;
            intent[i].act = 'T';
            intent[i].target = mine[best].id;
            intent[i].dir = -1;
            // Keep the carrier in range for this hand-off.
            if(manhattan(r.x, r.y, mine[best].x, mine[best].y) <= cfgv("transfer_range", 1)) {
                intent[best].act = 0;
                intent[best].dir = -1;
            }
        }
    }

    void handle_scans(vector<Intent>& intent) {
        if(turn < 8) return;  // opening ore is next to the vault; scanning can wait
        if(bank < cfgv("scan_cost", 25) + 50) return;
        if(turn - last_scan_turn < 18) return;
        int pick = -1, best = -1;
        for(int i = 0; i < (int)mine.size(); ++i) {
            if(intent[i].act && intent[i].act != 'M') continue;
            auto& r = mine[i];
            if(r.cls != "SCOUT" && turn < 30) continue;
            if(mine_rate(r) > 0 && ore[idx(r.x, r.y)] > 0) continue;  // never scan instead of mining
            int unknown_mines_zone = 0, unknown = 0;
            int rad = cfgv("scan_radius", 6);
            for(int dy = -rad; dy <= rad; ++dy) for(int dx = -rad; dx <= rad; ++dx) {
                if(dx * dx + dy * dy > rad * rad + rad) continue;
                int x = r.x + dx, y = r.y + dy;
                if(!inb(x, y)) continue;
                if(!scanned[idx(x, y)]) unknown_mines_zone++;
                if(tile[idx(x, y)] == '?') unknown++;
            }
            int score = unknown_mines_zone + unknown / 2;
            if(manhattan(r.x, r.y, W / 2, H / 2) <= 8) score += 20;
            if(r.cls == "SCOUT") score += 10;
            if(score > best && unknown_mines_zone > 12) { best = score; pick = i; }
        }
        if(pick >= 0) {
            intent[pick].act = 'R';
            bank -= cfgv("scan_cost", 25);
            last_scan_turn = turn;
        }
    }

    void handle_local_actions(vector<Intent>& intent) {
        for(int i = 0; i < (int)mine.size(); ++i) {
            auto& r = mine[i];
            if(intent[i].act == 'A' || intent[i].act == 'T' || intent[i].act == 'R') continue;
            int cap = cargo_cap(r);
            int rate = mine_rate(r);
            auto [px, py] = predicted_pos(r, intent[i]);
            // Deposit is automatic at end of turn; if we can deposit, do not walk away.
            if(r.cargo > 0 && near_home(px, py) && intent[i].act == 'M') {
                // keep the move only if we are not yet in deposit range at start and the step enters it
            }
            // One action per rover: a move and a mine cannot share a turn.
            // Stay on ore and extract; travel first, then mine on the following turn.
            if(rate > 0 && r.cargo < cap && !intent[i].retreat) {
                bool haul_home = count_cls("CARRIER") == 0 && r.cargo >= 20;
                if(!haul_home && intent[i].act != 'M' && ore[idx(r.x, r.y)] > 0) {
                    intent[i].act = 'X';
                    intent[i].dir = -1;
                }
            }
        }
        // After planned moves, miners already on ore should mine rather than shuffle.
        for(int i = 0; i < (int)mine.size(); ++i) {
            auto& r = mine[i];
            if(intent[i].act) continue;
            if(mine_rate(r) > 0 && r.cargo < cargo_cap(r) && ore[idx(r.x, r.y)] > 0 && !intent[i].retreat)
                intent[i].act = 'X';
        }
    }

    // ------------------------------------------------------------------ main decision
    vector<string> generate_commands() {
        vector<string> cmds;
        evaluate_ore_targets();
        evaluate_enemy_threats();
        handle_endgame();

        string spawn = choose_spawn();
        string upgrade = choose_upgrade();
        if(!spawn.empty() && bank >= cost_of(spawn)) {
            cmds.push_back("S " + spawn);
            bank -= cost_of(spawn);
            spawned_total++;
        } else spawn.clear();
        if(!upgrade.empty()) {
            int u = -1;
            for(int k = 0; k < NUP; ++k) if(upgrade == UP_NAMES[k]) u = k;
            if(u >= 0 && bank >= up_cost(lvl(u) + 1) + 30) {
                cmds.push_back("U " + upgrade);
                bank -= up_cost(lvl(u) + 1);
            }
        }

        vector<Intent> intent(mine.size());
        assign_rover_roles_and_goals(intent);
        handle_combat(intent);

        bool spawning = !spawn.empty();
        coordinate_moves(intent, spawning);
        handle_transfers(intent);
        handle_local_actions(intent);
        handle_scans(intent);

        // Coin pickup: if idle and coins sit underfoot, staying already collects them.
        for(int i = 0; i < (int)mine.size(); ++i) {
            auto& in = intent[i];
            if(!in.act) continue;
            if(in.act == 'M') cmds.push_back(string("M ") + to_string(mine[i].id) + " " + DIRC[in.dir]);
            else if(in.act == 'X') cmds.push_back("X " + to_string(mine[i].id));
            else if(in.act == 'A') cmds.push_back("A " + to_string(mine[i].id) + " " + to_string(in.target));
            else if(in.act == 'T') cmds.push_back("T " + to_string(mine[i].id) + " " + to_string(in.target));
            else if(in.act == 'R') cmds.push_back("R " + to_string(mine[i].id));
        }
        return cmds;
    }
};

int main() {
    ios::sync_with_stdio(false);
    cin.tie(nullptr);
    Bot bot;
    bot.parse_game_state_init();
    cout << "READY" << endl;
    cerr << "mybot_v2 player " << bot.me << " map " << bot.W << "x" << bot.H << "\n";
    while(true) {
        bot.read_turn();
        vector<string> cmds;
        try { cmds = bot.generate_commands(); }
        catch(const exception& e) { cerr << "[turn " << bot.turn << "] error: " << e.what() << "\n"; }
        string out = to_string(bot.turn) + ";";
        for(size_t i = 0; i < cmds.size(); ++i) out += (i ? ";" : "") + cmds[i];
        cout << out << endl;
    }
}
