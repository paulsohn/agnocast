"""Compare native gtest identities and outcomes across two isolated colcon builds."""
import collections
import pathlib
import sys
import xml.etree.ElementTree as ET


def results(directory):
    cases = collections.Counter()
    for xml in pathlib.Path(directory).glob("*.xml"):
        for case in ET.parse(xml).iter("testcase"):
            key = tuple(case.get(field) for field in ("classname", "name", "result"))
            cases[key] += 1
            if case.find("failure") is not None or case.find("error") is not None:
                sys.exit(f"Failure in {xml}: {key}")
    if not cases:
        sys.exit(f"No test cases in {directory}")
    return cases


reference, split = map(results, sys.argv[1:])
if reference != split:
    sys.exit(f"Missing: {reference - split}\nExtra: {split - reference}")
print(collections.Counter(case[-1] for case in split.elements()))
