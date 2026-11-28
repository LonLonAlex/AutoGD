AutoGD / GeoDashML Python runtime (Windows x64)

Install once:
    py -3.13 -m pip install numpy torch

The mod starts autogd_worker.py from its packaged resources directory.
The worker imports the original gdrl/policy.py and gdrl/ppo.py.
Python stderr is written to autogd-ppo-python.log in the mod persistent folder.
