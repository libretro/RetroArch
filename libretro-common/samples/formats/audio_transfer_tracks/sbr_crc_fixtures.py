# Copyright (C) 2026 The RetroArch team.
# SPDX-License-Identifier: MIT
"""FDK v2.0.3 (716f439) CRC-10 SBR test streams.
The test encoder enables crcSbr and labels its payload EXT_SBR_DATA_CRC;
advance its dormant CRC writer past the reserved checksum field.
48 kHz PCM, 0.36 s, stereo tones 997/1301 Hz; mono uses 997 Hz.
Stereo SBR is 48 kbit/s, mono SBR/PS 32 kbit/s. ADTS protection=1,
TPSUBFRAMES=1/4. Gold checksums include the final SBR alignment bits.
No FDK library is required to run the regression tests.
"""
import base64
import zlib

STREAMS = {
    'mono-1': (2, 1, (
        'eNr7/yHCQdQpZIYHo4NTw+L44LseDA4MQPCA7QcjV9QgAnH/gS6VcLKpymOUmTnDdmfg0mvueZM4VEOf/nq59b36X3v5KKdZNf02'
        'Spuibq0t4JC6IJrBebP2+M36wwcOLuqwDEuoadzH+H6K7znOTcI3bJtn3LDsbU5YseIjq8V1j88i3MbXFRYFTnDxmKjF8OTH/e8L'
        'H3/RZJ8+kWPJz3c2G11964OMz+fbru762Oyw/f+Hk54bjjAF/djuxtd7sXW3hlSs+KLGi1X6Nvx7QxavnF12VdVC5a/ZzaqzXLp3'
        'PgsKXLy/QgQUoowHQD4QaXK5GcvI9kUzbJZRi8yCjdWn5t+YH/XyecXWPv0fP34K60RtzbpyQtFo0rlta1eLysj0y36df+Cb39FD'
        'cUrR3a/vX/pbfn/3yf8lHV0JE6eG9DFLfr0zS0jFUFJL8dCWJStdVZJiD7zXidLZErEy6K3FjEsOqba213Zc7QzetnnHbJ5Xk4Ij'
        'd3wPe3U7aFFj0tX12zYz7mHfPLFSpWsFA8POAAYG5gZmdpAbhZNCWrMZxUwYvyl0dDApMcw/wco7/2ROlP9j9QaOT142YR84hRlY'
        'GhawzYvsTP7VAPQb76smkS00BntAThNNCjn9lZEN5LQd4ttSDz6+rzzhb1VBU9zdUE72ey/f3eA0ADqHj+HeHUXvgQMHoE5dew8S'
        'ihMmMNWrsPJ3Ct9UmH5s3zrnyZ5P0xsZVYK5GkI1M0IkblkHMp0BJRHzjR1Bl+gLPvyHFAA9xowSYKf2sNQ3iKnzKs7rcr9/z039'
        'UH7O5IcVd8QZktj6rjhsBrmS980jmkc2nvh/eo9RAZI0WZTsbzGw7+u8mKnP9oOjTaknYmFAh6jXE4YYhou3OsQSQJlu7xSnafQG'
        '09mhTi27xagCdmoLiyJDh//PBrYYFblNNqu3Cc81vRUhLs4Qwrh4q4DOAaBDmasdWnUHAOiDnCqu5OKQDox/fbUGyyCu1qLfantX'
        '96orbLrmqeXE+P/9inK3njbNO3+Pf7W//vf/ng/bdH5+Pf+ibvP7+Sk3e+cs//bnnVCSoCH3f/vZSz6cPfid/0X9z//tN02X1guf'
        '/5+vljJp5fS1LBP7qre93flevHvtzPnWza/kAx6dCZLQPX+nPvjX/PUf687nxswr/MF/rfbzdWOXS+536ov/1j//W2+67d+DhPSX'
        'Py69EDB/1MC00Yz1GCwV8oEcLvlIgX8no5CJrksEB2uLW8HkGK3OPsk9Zxa8OpGZdOhsxGJ5/kWBoYICukfvxAf9LX+yc1XSnI/9'
        'BX+Pf94/8fjCb7Infx1nym98//6dUU0Nlxzv+lnl5eUFdnbS5ffv9H/8IPz+/U+paK/T+g22fx/WP35w8vv31v/9bXe/f2/5L8/m'
        'v3+n/OMHh+/fE/5TYza/vsL/44dbtX8f2h8/nHz/nuDHDzeAympqJNK/K05+bPD9+wU7O2Pu4zKFTZtO6194msuQ97p4JUOmkagD'
        'A/sSBnaGBwC086qi'
    )),
    'mono-4': (2, 1, (
        'eNr7/yHCITQpnGE2Yxjj5+t3GB2cGhbHB9/1YHBgAIIHbN8buaIGAYhz5WSUmTnDdrfo1GvueZM4VEN+/4mR9P9TZ7dDWfZT1t4d'
        'rilbt0Y9EDBdoHVBeNPv/k3/2xubXesu63kzZ//n3v/h8CfhA+qKb9pX2Dq+O3q2WFRUfoH5F/079Xu9i2yLvKYxCshMWn6LXc0q'
        '/vvCx1802adP5Fjy853NRlff+iDj8/m2q7s+Njts//85ZcmNJEfNmujFQiV5PboXd/DqdV90eLFXfB5L1Mrebb1zPtWJqWyVPlFe'
        'fMbF2b1uQQAoDNnPTmdk+6IZNsuoRWbBxupT82/Mj3r5vGJrn/6PHz+FdaK2Zl05oWg06dy2tatFZWT6Zb/OP/DN7+ihOKXo7tf3'
        'L/0tv7/75P+Sjq6EiVND+pglv96ZJaRiKKmleGjLkpWuKkmxB97rROlsiVgZ9NZixiWHVFvbazuudgZv27xjNs+rScGRO76Hvbod'
        'tKgx6er6bZsZ97Bvnlip0rWCgWEn0G3MDczs+zYxipkwflPo6GBSYph/gpV3/smcKP/H6g0cn7xswj5wCjOwNCxgmxfZmfyrAegZ'
        '3rdKIlsGAuypv/QfmlTnMLozfrz+hpEN5O4d4ttSDz6+rzzhb1VBU9zdUE72ey/f3eA0ALqVj+HeGUVv+oMDGz0gYTphAlO9Cit/'
        'p/BNhenH9q1znuz5NL2RUSWYqyFUMyNE4pZ1INMZUAox38oRdGlAwIfryYwSYKf2sNQ3iKnzKs7rcr9/z039UH7O5IcVd8QZktj6'
        'rjhsZgBH/aGBiXpI/AcWMSpAEiqLkv0tBvZ9nRcz9dl+cLQp9UQsDOgQ9XrCEMNw8VaHWALQrYx7NzhNGyAwnX1+MgDw0bd1'
    )),
    'stereo-1': (2, 2, (
        'eNrdlns01GkYx38z7hPN5L7CzDTkHpHMYpkmhlxyLyZ3OaK2VHILMy5DNexoVkLGREhDyTWVdZ+kXFIr61JG03VXZWILw/x2hk6n'
        'v3f/2FPff57znveP9/k83+d93hec9SWjoOSHEWi0PaDoDiG8U7HO3YsHhFJXBUzklqCKjd+xWkEh/5YyuzoTtGs/WWyIQ4L3+CYn'
        'bjS3KGB4xWN9IhdifrQ5yuOlWrQ7TOV5O3shzHGoKJwPSucVKLW4XLIpFJ4+3QMNqjrUd/ZackhQPTxErnsjwfo4b6jXetTcx8dj'
        'Iiy1vTSFu/LnvrPzK2bH+Cf05pZj2RGDjpnD6w0q7p2/++7EpE3NbWdqMOTyDPZR03EVVX+BDgzcErKEt79wGyHHYFJjQtfnjCEo'
        '0bkzS7oaKmXz7luzw1RnOQCEeqhg4sDYkM50qLNHa+Z7N6Jtbxq81pMA43XEpWf9MiLo82aQSBOLHx+zznHeKMn/3iPnLq2Wq+Qo'
        'MyBguvLbLcahvZT+5uCYcIVTL/ReXi0oUik5p7+H0Ty0FXvncGyvnbuM6+NTRs8Tr0YnZJVN3Lp3vMmInVD8Bu6610P/9H6jY/p5'
        'saUNkuSqrgGweKx2+ZXLWOojy7vrfBE3UPHhxkTpX5PKdjI66aoBd6Lez1M6gFVxREVHQ3FtBehE2ieyFBmiKIknop4jyAGvbLYn'
        'TLMprKNJUr1d7S8kiBQDZ2enPfond8UpNf1sT7v+qLV7Kaj5LHCXoRXRkqUxRm/QpbvRKHNES8PGFY1rowt8Kz9WFKv61pMwxeZj'
        'sbf9/Uq9vFmsosjKIt3dfP7rM/uHZxq3IzI0m42ohscENOOudd7PFuC01L+6ZdV3XOlV90dk10WNsOjuZxmMKCfZmrHHI02h57Q5'
        'JLOC2C1s9j5sLB6yiWXac5M6a5eLj5/Zqoh8X+6EHJ/braDGwRByTtSwsB9NzRrqWLuwTFmTzp4fCossLNLjUHvpjtdYAFABABDA'
        'RFgFWSBaVAdEWhKmFq12CuhCyYGa8DpJnBhh//UQnZeDJg52464xZKceZQBohqg9lI6nNtFvmlZNjBfm2y6S12oJaW3F5/97nZcC'
        'VwdAkue0KIdQFASUF+VAnBnD8UKRLsZ+T45Mbq6HGCB8ATHX5zX2Os/aWgjz1UMRZuJoIQUEQhYDJJc6YcRvVIGf+Su7RfxpKAlQ'
        'GV4nkYHCLEOzek7P5Dpzg/ai+8o/NHTAMqJFVihvccdQi3YOP4Vp0yuumx/1xM+tOXGkElHx7Ynzmd/gqYgfipEBVUX++xZvy0zU'
        'Q5ISVJkyv9W7sTNqdgQDVS39+Xfe2FIDIzGtXU6cUXYfrF8ILilsg7by/9KF/5++9H+FxCq/8A6iVu/glN3rxvPpSeI7NxAMvdeM'
        'N8I6aKhmVVnyDBuvllafoasUrPoulhxNMfpmZfyZP9dhjd8K1BLxS/pradZbVzcrMMzH/VfxFc1tnJHizCtLW9VbAy7XUulKBatD'
        '7Dvh/6McrUYDO6RA0HCg3uMBrk5a3A6ib6pMidWaS18ZjsrNQ8fPDzi9A43P38+DsFhVGQH5fuFAXSa6zgpDCM3t63ezXWktpDtV'
        'BjbKE6xsjFXCmHuIUJMDw6VpmyJsqexnrwZKMJI5aroozoBwdmNnZ5fIgLsjCqpQEhV+JlsCkXbT2y2YsM+gZWRyiViuLe0hHXKJ'
        'kCOrbrV9bm7u7f0Yq4TFj28HSrQyMQfGt1OhqTPLpBG+cRM/aFCQpRnYMPo0hXSuNz81U3iEO37z2A0mTXi+xeEnN68/MBm+RMgE'
        'timPsHet6197NorxX/W/VtchjxQRPxkOggqRGBzOUF5Xtgvu7eIKLy59kOOdrgOzV/LYAJ0MYP9tPJriXFS5GVT9BJ8kWS0iAwa0'
        'LwIn+fxsJhKalX7wJWNqarI+KUmcz099JkOzP41G63xwOS0YdIg6WXyw2m9/Roa5p2yxnqKPHWGWz+WZeKVRJAwP6OrXwGCW2w6/'
        '4F0sqyyMT8uf3uFKhMHuUyRSaA9fGPQik6UWFvqZpK/DTyvzSC7XNPlLgNOyu6emcGtbXxYLmgIBl8vlrOUoZtve0sebNVtdSMZN'
        'TTIXFszaBLNM7nSj8H+A3NiZeOHDjoBIU2XhYz0PSEPIAISM/QdPbhLA'
    )),
    'stereo-4': (2, 2, (
        'eNr7/yGioUGpmeEjUyZzWbGloqIrg0gAo9s7cZsJ4U4MQCAjwWDA+5NJZMswBHtWmCj6nmlgPv+gnv9IRG3NYdfKzqvmza1h0//1'
        '9B3/u1++3mRh5Kfan64uWw2ZQ5jYlrAGMdXVf6iff/KRmsIPOxkH1V9tZ842/0j+PVtuszPbw97F0m5aEiuSFrZJMDAYHOZ/nf8i'
        'fsf/qmlPqp5M1WFSsFT138LnU7I/rX3mlSVKylc5tsbYrdnt3Z3AuPxL7MNf90795K1/VLD+0zP5JSqRuzcy3Lz5Y/vRDivzFCfR'
        'Q86bXywoieu+6HDMsCf5ewEDw7P1vL3beud8qhNT2Sp9Iu/L18V/KhR+fVVJWC/DXmFR8bG//1qoevxdu3caazhWTFumkNXgcKVh'
        'lYNf/pdf+Xe/7s3gP+JpN9Gn7NSWz2FnfLnPe03V9rudPmNOsrl18iINlmWvXcQ+2YbtsDl8MfduquWtFo2CS5VCt+cyTG28EsvT'
        'knhaMXtiyOKt/Ht4vXZmfKn/PNv0/9f5X+fskDVeliibHsFl0BXfVitX0uf1/+wnuRlHSlyb2YzD65foMYABu1+8YlX/9wb2BkYt'
        '9a0XZzgy/uqzjn1uZ1ad+YY75NEP/v72GZ8c5zrzsC30unTp0tSueZdij+ZGBya/MXlv8G/62yUORuqeku8Uj5elrDmlMvnxw5pr'
        'fd263smpRz7OWVbqxTbb7HVM1pGVtyPv+LaVempI5dzcnFP1x3Bm4+vDnDJJkSbVugIt/JG7V8WujZ1/8fnpk9lgOzs/HOZRKcgq'
        'PC7OoqyTnp4eNenV6c4j51aWqs4tfLf26qZFrRPPFfMdvbFjdTrfCQeVULeI6YZ1HJM4/GXblJr/ful0/h2Xeaj6jbbmm9Cuyo3u'
        'TenCnXOzUp44GqWcnMv/p8aRQ/rg7gnaJ1XCQxkYghoYGBqAiYSBjcFC5YeiVAfDIQXe/3L8G9kcmN1SNiSqPztn4O5yy7ekweuI'
        'GAPDNkapSxwV3Vsn7TRacfvWzGn2PxsgIcm4Z4fTNLLBdPb23/9BBQBTPcNHxo9MH42OgJySpMD4XwjklKg3Nx0+Jsn76Efezb+j'
        'tolRWyCCgdn3yRpX9Uf7drh9WX0+3ZhF0QDoCsYGZga2X45cUUMMxBWmgjzcpMD6X4x/I2uLgvIfpvYjnW8meD+OD1c8ueTT5gNc'
        'LQWgKBDTC1DunuV88R6X6qSlG0wLg5w+Q2Igf63A0iELHrS6g/zPpMz5XwIU4RFzTNqqNOXrKyXmc+7d5H+0ZY1jAsOKHWemHXtp'
        '3x2XqbznkNeD60dPcp0Bp1wGxn0HKEh9Aw+ms3NEgf0PzHsK4Lx33+XFlunNNSzOgm46IZCI17Vwl5VoX2H1UWfL2oWruyaJzwDH'
        'O3PtilbdoQ702xoBGvPBdQ=='
    )),
    'ps-1': (2, 1, (
        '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'
        'yA=='
    )),
    'ps-4': (2, 1, (
        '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'
    )),
}

def unpack(encoded):
    return zlib.decompress(base64.b64decode(encoded))
