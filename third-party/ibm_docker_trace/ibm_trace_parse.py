
import json
import datetime
import sys

def get_requests(files):
    ret = []
    exsisting_uris = set()
    for filename in files:
        with open(filename, 'r') as f:
            requests = json.load(f)
    
        for request in requests:
            method = request['http.request.method']
            uri = request['http.request.uri']
            if (('GET' == method) or ('PUT' == method)) and ('blobs' in uri):
                size = request['http.response.written']
                if size > 0:
                    # timestamp = datetime.datetime.strptime(request['timestamp'], '%Y-%m-%dT%H:%M:%S.%fZ')
                    duration = request['http.request.duration']
                    client = request['http.request.remoteaddr']
                    r = {
                        'uri': uri, 
                        'size': size, 
                        'method': method, 
                        'duration': duration,
                        'client': client
                    }
                    if uri not in exsisting_uris:
                        exsisting_uris.add(uri)
                        ret.append(r)
    # return ret[:limit]
    return ret

if __name__ == '__main__':

    if len(sys.argv) < 2:
        print('Usage: python ibm_trace_parse.py <log files>')
        sys.exit(1)

    files = sys.argv[1].split(',')

    requests = get_requests(files)

    # Print csv:
    # uri, method, size
    for r in requests:
        if r['size'] > 16384:
            print(f"{r['uri']},{r['method']},{r['size']}")
