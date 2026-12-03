# -*- coding: utf-8 -*-
"""Generator ksiazki startowej dla GameGeneration (jednowatkowy, wznawialny).

Faza A: wszystkie unikalne pozycje o glebokosci 1..MAX_PLY (BFS po pliach, deduplikacja po rekordzie
        BookPosition; glebokosc = najmniejszy ply, na ktorym pozycja wystepuje). Kazda ewaluowana
        Stockfishem (go movetime 100). Do ksiazki trafiaja pozycje z 0 < |cp| <= 100 (bez mata i bez 0 cp).
Faza B: losowe partie. Przy --skip-phase-a (tryb zrownowazony): wybierany jest ply z pasma depth_min..depth_max
        z najmniejsza liczba zaakceptowanych, szukamy dla niego pozycji az do akceptacji, potem wybieramy od nowa.
        Duplikaty (rowniez wzgledem fazy A i rejektow) sa pomijane.
Koniec po TARGET zaakceptowanych pozycjach (lacznie z faza A).

Pliki w katalogu --job:
  candidates.tsv  - kandydaci fazy A, w kolejnosci ewaluacji (naglowek JSON + wiersze ply<TAB>playable<TAB>FEN)
  journal.jsonl   - dziennik: JEDNA linia na kazda ewaluacje, dopisywana i flushowana po kazdej ewaluacji
  book.bin        - migawka ksiazki (zapis atomowy: tmp + os.replace)
  run.log          - postep (przekierowanie stdout przy uruchamianiu w tle)
  gen.lock        - blokada: jeden proces na katalog

Uzycie:
  python gen_book.py --job D:\\nina-chess\\book --enumerate-only   # tylko BFS + candidates.tsv
  python gen_book.py --job D:\\nina-chess\\book                    # pelne uruchomienie / wznowienie
  python gen_book.py --job <katalog> --max-evals N                # limit LACZNEJ liczby ewaluacji (testy)
"""
import argparse
import gc
import json
import os
import random
import sys
import time

import chess

from book_lib import (NUM_SLOTS, Stockfish, cp_white, depth_to_slot_index, encode,
                      in_range, is_playable, random_walk, write_book)

MOVETIME_MS = 100
SHUFFLE_SEED = 20251111       # stale tasowanie pozycji z ostatniego ply (fazy A) -> deterministyczna kolejnosc
SNAPSHOT_EVERY_S = 1800       # migawka book.bin co 30 min
PROGRESS_EVERY = 25           # log postepu co 25 ewaluacji


def log(msg):
    print(time.strftime("%Y-%m-%d %H:%M:%S ") + msg, flush=True)


def enumerate_candidates(max_ply):
    """BFS po pliach z deduplikacja. Zwraca (lista (ply, playable, fen) w kolejnosci ewaluacji, per_ply)."""
    start = chess.Board()
    seen = {encode(start)}        # pozycja startowa (ply 0) nie wchodzi do ksiazki
    frontier = [start]
    found = []
    per_ply = {}
    for ply in range(1, max_ply + 1):
        t0 = time.time()
        nxt = []
        for b in frontier:
            for m in list(b.legal_moves):
                b.push(m)
                k = encode(b)
                if k not in seen:
                    seen.add(k)
                    found.append((ply, is_playable(b), b.fen()))
                    if ply < max_ply:
                        nxt.append(b.copy(stack=False))
                b.pop()
        per_ply[ply] = sum(1 for p, _, _ in found if p == ply)
        log(f"BFS ply {ply}: unikalnych pozycji={per_ply[ply]}, czas={time.time() - t0:.0f} s")
        frontier = nxt
    shallow = [x for x in found if x[0] < max_ply]
    deep = [x for x in found if x[0] == max_ply]
    random.Random(SHUFFLE_SEED).shuffle(deep)
    return shallow + deep, per_ply


def write_candidates(path, max_ply, items, per_ply):
    meta = {"max_ply": max_ply, "per_ply_unique": per_ply, "n": len(items),
            "n_playable": sum(1 for _, pl, _ in items if pl)}
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(json.dumps(meta) + "\n")
        for ply, playable, fen in items:
            f.write(f"{ply}\t{int(playable)}\t{fen}\n")
    os.replace(tmp, path)
    return meta


def load_candidates(path):
    with open(path, encoding="utf-8") as f:
        meta = json.loads(f.readline())
        items = []
        for line in f:
            ply, pl, fen = line.rstrip("\n").split("\t", 2)
            items.append((int(ply), pl == "1", fen))
    return meta, items


def replay_journal(path, stats):
    """Odtwarza stan z dziennika: zbior kluczy ewaluowanych i liste zaakceptowanych (depth, rekord)."""
    evaluated = set()
    accepted = []
    if not os.path.exists(path):
        return evaluated, accepted
    with open(path, encoding="utf-8") as f:
        for line in f:
            try:
                o = json.loads(line)
                board = chess.Board(o["fen"])
            except (ValueError, KeyError):
                continue          # niepelna linia po awarii procesu - ignorujemy
            k = encode(board)
            evaluated.add(k)
            src = o["s"]
            stats[src]["evals"] += 1
            stats[src]["ok"] += o["ok"]
            stats["total"] += 1
            if o["ok"]:
                accepted.append((o["d"], k))
    return evaluated, accepted


def snapshot(book_path, accepted):
    slots = [[] for _ in range(NUM_SLOTS)]
    for depth, rec in accepted:
        slots[depth_to_slot_index(depth)].append(rec)
    tmp = book_path + ".tmp"
    write_book(tmp, slots)
    os.replace(tmp, book_path)
    return [len(s) for s in slots]


def run(args):
    job = args.job
    cand_path = os.path.join(job, "candidates.tsv")
    journal_path = os.path.join(job, "journal.jsonl")
    book_path = os.path.join(job, "book.bin")

    if args.skip_phase_a:
        # Faza B (glebokosc >= depth_min > max_ply) nie koliduje z kandydatami fazy A, wiec pliku nie czytamy.
        if args.depth_min <= args.max_ply:
            raise SystemExit("--skip-phase-a wymaga depth_min > max_ply")
        cands, cand_keys, n_A_playable = [], [], 0
        seen = {encode(chess.Board())}
        meta = {"max_ply": args.max_ply}
    else:
        if not os.path.exists(cand_path):
            log("Brak candidates.tsv - liczę fazę A (BFS)...")
            items, per_ply = enumerate_candidates(args.max_ply)
            write_candidates(cand_path, args.max_ply, items, per_ply)
        meta, cands = load_candidates(cand_path)
        if meta["max_ply"] != args.max_ply:
            raise SystemExit(f"candidates.tsv ma max_ply={meta['max_ply']}, podano {args.max_ply}")
        cand_keys = [encode(chess.Board(fen)) for _, _, fen in cands]
        seen = set(cand_keys)
        seen.add(encode(chess.Board()))
        n_A_playable = meta["n_playable"]

    stats = {"A": {"evals": 0, "ok": 0}, "B": {"evals": 0, "ok": 0},
             "total": 0, "draws": 0, "unplayable": 0, "dups": 0, "sec": 0.0, "session": 0}
    evaluated, accepted = replay_journal(journal_path, stats)
    seen |= evaluated
    if not args.skip_phase_a:
        log(f"Kandydaci fazy A: {meta['n']} (playable {n_A_playable}), per ply: {meta['per_ply_unique']}")
    log(f"Dziennik: {stats['total']} ewaluacji wczesniej, zaakceptowanych {len(accepted)}")

    # Dziennik: jesli poprzedni proces zginal w polowie linii, dopisujemy znak nowej linii.
    if os.path.exists(journal_path) and os.path.getsize(journal_path) > 0:
        with open(journal_path, "rb") as f:
            f.seek(-1, os.SEEK_END)
            last = f.read(1)
        if last != b"\n":
            with open(journal_path, "a", encoding="utf-8") as f:
                f.write("\n")
    journal = open(journal_path, "a", encoding="utf-8")

    # Faza B zrownowazona: liczniki zaakceptowanych na kazdy ply z pasma depth_min..depth_max.
    band = list(range(args.depth_min, args.depth_max + 1))
    band_counts = {d: 0 for d in band}
    for d, _ in accepted:
        if d in band_counts:
            band_counts[d] += 1

    def done_count():
        return sum(band_counts.values()) if args.skip_phase_a else len(accepted)

    def target_left():
        return done_count() < args.target

    def pick_least_ply(rng):
        least = min(band_counts.values())
        return rng.choice([d for d in band if band_counts[d] == least])

    def budget_left():
        return args.max_evals == 0 or stats["total"] < args.max_evals

    def session_left():
        return args.max_session_evals == 0 or stats["session"] < args.max_session_evals

    def progress():
        sec_per = stats["sec"] / max(1, stats["session"])
        rem_A = 0 if args.skip_phase_a else max(0, n_A_playable - stats["A"]["evals"])
        p_A = stats["A"]["ok"] / stats["A"]["evals"] if stats["A"]["evals"] else 0.5
        p_B = stats["B"]["ok"] / stats["B"]["evals"] if stats["B"]["evals"] >= 50 else 0.42
        need_B = max(0.0, args.target - done_count() - rem_A * p_A)
        rem_evals = rem_A + need_B / p_B
        eta_days = rem_evals * sec_per / 86400
        log(f"faza A {stats['A']['evals']}/{n_A_playable} (ok {stats['A']['ok']}) | "
            f"faza B {stats['B']['evals']} (ok {stats['B']['ok']}) | zaakceptowane {done_count()}/{args.target} | "
            f"sesja {stats['session']} ewal, {sec_per:.2f} s/ewal | pozostalo ~{rem_evals:,.0f} ewal "
            f"(~{eta_days:.1f} dni)")
        if args.skip_phase_a:
            log(f"  na ply {band_counts}")

    last_snap = [time.time()]

    sf = Stockfish()
    log(f"Silnik: {sf.name}, Threads=1, movetime={MOVETIME_MS} ms")

    def evaluate(board, depth, src, key):
        t0 = time.time()
        fen = board.fen()
        score = sf.evaluate(fen, MOVETIME_MS)
        stats["sec"] += time.time() - t0
        ok = in_range(score, board)
        entry = {"fen": fen, "d": depth, "s": src,
                 "k": score[0] if score else None,
                 "cp": cp_white(score, board) if score and score[0] == "cp" else None,
                 "ok": 1 if ok else 0}
        journal.write(json.dumps(entry, separators=(",", ":")) + "\n")
        journal.flush()
        evaluated.add(key)
        stats[src]["evals"] += 1
        stats[src]["ok"] += 1 if ok else 0
        stats["total"] += 1
        stats["session"] += 1
        if ok:
            accepted.append((depth, key))
            if depth in band_counts:
                band_counts[depth] += 1
        if stats["session"] % PROGRESS_EVERY == 0:
            progress()
        if time.time() - last_snap[0] >= SNAPSHOT_EVERY_S:
            counts = snapshot(book_path, accepted)
            last_snap[0] = time.time()
            log(f"Migawka book.bin: razem {len(accepted)}, na slot {counts}")
        return ok

    if args.skip_phase_a:
        # Migawka po replayu: book.bin zgodny z dziennikiem od pierwszej sekundy.
        counts = snapshot(book_path, accepted)
        log(f"Migawka startowa: razem {len(accepted)}, na slot {counts}")

    try:
        # ---- Faza A: wszystkie unikalne pozycje o glebokosci 1..max_ply ----
        stopped = False
        if args.skip_phase_a:
            log("Faza A pominieta (--skip-phase-a).")
        else:
            log(f"Faza A: do ewaluacji pozostalo {n_A_playable - stats['A']['evals']} z {n_A_playable}")
            for idx, (ply, playable, fen) in enumerate(cands):
                if not (target_left() and budget_left() and session_left()):
                    stopped = True
                    break
                if not playable or cand_keys[idx] in evaluated:
                    continue
                evaluate(chess.Board(fen), ply, "A", cand_keys[idx])

        # ---- Faza B: losowe partie, glebokosc depth_min..depth_max ----
        if not stopped:
            seed = int.from_bytes(os.urandom(8), "little")
            rng = random.Random(seed)
            log(f"Faza B: losowe partie, glebokosc {args.depth_min}..{args.depth_max}, ziarno={seed}")
            if args.skip_phase_a:
                log("Tryb zrownowazony: szukam pozycji dla ply z najmniejsza liczba zaakceptowanych.")
            depth = None   # ply, dla ktorego aktualnie szukamy pozycji
            while target_left() and budget_left() and session_left():
                if depth is None:
                    depth = pick_least_ply(rng) if args.skip_phase_a else rng.randint(args.depth_min, args.depth_max)
                board = random_walk(rng, depth)
                stats["draws"] += 1
                if board is None or not is_playable(board):
                    stats["unplayable"] += 1
                    continue
                key = encode(board)
                if key in seen:
                    stats["dups"] += 1
                    continue
                seen.add(key)
                if evaluate(board, depth, "B", key):
                    depth = None   # znaleziono - wybieramy ply od nowa
    except KeyboardInterrupt:
        log("Przerwano (Ctrl+C) - zapisuje migawke.")
    finally:
        journal.close()
        sf.close()
        counts = snapshot(book_path, accepted)
        log(f"Koniec. Zaakceptowane {len(accepted)}, na slot {counts}, "
            f"losowania B {stats['draws']}, niegrywalne {stats['unplayable']}, duplikaty {stats['dups']}")
        log(f"Ksiazka: {book_path}")


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    gc.disable()   # wznowienie z dziennikiem: miliony obiektow -> cykliczny GC spowalnia replay O(n^2)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--job", required=True, help="katalog roboczy (dziennik, kandydaci, book.bin)")
    ap.add_argument("--max-ply", type=int, default=5, help="maksymalna glebokosc fazy A (domyslnie 5)")
    ap.add_argument("--target", type=int, default=1_000_000, help="liczba zaakceptowanych pozycji")
    ap.add_argument("--max-evals", type=int, default=0, help="limit LACZNEJ liczby ewaluacji (0 = bez limitu)")
    ap.add_argument("--max-session-evals", type=int, default=0,
                    help="limit ewaluacji w TYM uruchomieniu (0 = bez limitu; do testow)")
    ap.add_argument("--skip-phase-a", action="store_true", help="pomin faze A (kandydaci ply 1..max_ply)")
    ap.add_argument("--depth-min", type=int, default=6, help="min. glebokosc losowej partii (faza B)")
    ap.add_argument("--depth-max", type=int, default=16, help="max. glebokosc losowej partii (faza B)")
    ap.add_argument("--enumerate-only", action="store_true", help="tylko BFS i zapis candidates.tsv")
    args = ap.parse_args()
    os.makedirs(args.job, exist_ok=True)

    if args.enumerate_only:
        cand_path = os.path.join(args.job, "candidates.tsv")
        if os.path.exists(cand_path):
            raise SystemExit(f"{cand_path} juz istnieje")
        items, per_ply = enumerate_candidates(args.max_ply)
        meta = write_candidates(cand_path, args.max_ply, items, per_ply)
        log(f"Zapisano {meta['n']} kandydatow, w tym playable {meta['n_playable']} -> {cand_path}")
        return

    lock_path = os.path.join(args.job, "gen.lock")
    try:
        lock = open(lock_path, "x")
    except FileExistsError:
        raise SystemExit(f"Blokada {lock_path} istnieje - inny proces dziala. "
                         f"Jesli zaden nie dziala, usun ten plik i uruchom ponownie.")
    lock.write(str(os.getpid()))
    lock.close()
    try:
        run(args)
    finally:
        os.remove(lock_path)


if __name__ == "__main__":
    main()
