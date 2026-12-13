import pprint

graph = {
        "a": {"b", "c"},
        "b": {"d", "e"},
        "c": {"f", "h"},
        "d": {"g"},
        "e": {"g"},
        "f": {"h"},
        "g": {"b", "h"},
        "h": {},
    }

dom = {}
idom = {}
predecessors = {}

def recompute(n):
    sets = [dom[p] for p in predecessors[n]]
    if not sets:
        return set(n)
    return set.intersection(*sets) | set(n)

def intersect_dom(preds):
    sets = [dom[p] for p in preds]
    if not sets:
        return None
    res = set.intersection(*sets)
    for x in res:
        strict_dom = dom[x] - set(x)
        res = res - strict_dom
    assert len(res) == 1
    return res.pop()

def main():
    print("--- graph ---")
    pprint.pprint(graph)

    for k in graph.keys():
        dom[k] = set(graph.keys())
        predecessors[k] = set()

    for k, v in graph.items():
        for suc in v:
            predecessors[suc] |= set(k)

    print("--- preds ---")
    pprint.pprint(predecessors)

    print("--- dom ---")
    pprint.pprint(dom)

    changed = True
    while changed:
        changed = False
        for n in graph.keys():
            new = recompute(n)
            if new != dom[n]:
                dom[n] = new
                changed = True

    print("--- dom ---")
    pprint.pprint(dom)


    for n in graph.keys():
        idom[n] = intersect_dom(predecessors[n])
    print("--- idom ---")
    pprint.pprint(idom)


if __name__ == '__main__':
    main()
