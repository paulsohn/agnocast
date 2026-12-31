"""Define comparison cases separately from the processes that execute them."""
from itertools import product

PILOT = 'rmw_agnocast'
CYCLONE = 'rmw_cyclonedds_cpp'
ZENOH = 'rmw_zenoh_cpp'
NATIVE = ('coupled', 'split')
STACKS = (*NATIVE, PILOT, CYCLONE, ZENOH, 'zenoh_shm')
VARIANTS = ('U', 'P', 'L', 'B')
LAYERS = ('middleware', 'application', 'replay')
SIZES = {'scalar': 8, 'imu': 0, 'path': 512, 'image': 4194304, 'small-image': 65536}
CASES = {
    'middleware': tuple(f'{kind}-{rate}' for kind in SIZES for rate in (10, 50)
                        if kind != 'small-image' or rate == 50),
    'application': ('crop-10', 'crop-50', 'branched-10', 'branched-50', 'sync'),
    'replay': ('fresh', 'traffic'),
}


def select(text, choices):
    items = text.split(',')
    if len(set(items)) != len(items) or not set(items) <= set(choices):
        raise ValueError('Choose distinct entries from ' + ','.join(choices))
    return items


def plan(args):
    smoke = args.action == 'smoke'
    layer = args.layer
    if args.full_road and layer != 'replay':
        raise ValueError('--full-road requires --layer replay')
    cases = CASES[layer]
    if args.full_road:
        cases = [f'{g}-{c}' for g in ('fine', 'coarse') for c in cases]
    if args.cases:
        cases = select(args.cases, cases)
    elif smoke:
        cases = {'middleware': ['scalar-50', 'imu-50', 'path-50', 'image-10'],
                 'application': ['crop-10', 'sync'], 'replay': [cases[0]]}[layer]
    rounds = 1 if smoke else args.rounds
    if rounds < 1:
        raise ValueError('Use at least one round')
    stacks = select(args.middleware, STACKS)
    variants = select(args.variants, VARIANTS)
    jobs = []
    for n, case in product(range(rounds), cases):
        if layer == 'middleware':
            skip, count = 10, 12 if smoke else 60
        elif layer == 'application':
            skip, count = (2, 24) if case == 'sync' else (10, 60)
        else:
            skip, count = (32, 152) if case.endswith('traffic') else (10, 20 if smoke else 120)
        block = []
        for stack in stacks:
            choices = variants
            if layer == 'middleware':
                choices = ['default']
                if stack == PILOT and 'image' in case:
                    choices.append('view')
                    if case.startswith('image-'):
                        choices.append('reserved-view')
            elif stack in NATIVE:
                choices = ['native' if stack == 'split' else 'graph-native']
            for variant in choices:
                block.append(dict(case=case, layer=layer, variant=variant, middleware=stack,
                                  frames=count, skip=skip, round=n+1))
        k = n % len(block)
        for job in block[k:] + block[:k]:
            jobs.append(dict(id=f'{len(jobs)+1:04}', **job))
    return dict(rounds=rounds, jobs=jobs)
