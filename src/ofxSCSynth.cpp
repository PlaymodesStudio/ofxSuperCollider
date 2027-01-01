/*-----------------------------------------------------------------------------
 *
 * ofxSuperCollider: a SuperCollider control addon for openFrameworks.
 *
 * Copyright (c) 2009 Daniel Jones.
 *
 *	 <http://www.erase.net/>
 *
 * Distributed under the MIT License.
 * For more information, see ofxSuperCollider.h.
 *
 *---------------------------------------------------------------------------*/

#include "ofxSCSynth.h"

ofxSCSynth::ofxSCSynth(std::string name, ofxSCServer *_server) : ofxSCNode(_server)
{
	this->name = name;
}

ofxSCSynth::~ofxSCSynth()
{
    // Destruction discards unsent controls. A parent group may already have
    // freed this synth, or /n_go may still be pending; replaying creation args
    // here sends /n_set(n) to a node that no longer exists. free() sends its
    // command immediately, independently of the parameter queues.
}

void ofxSCSynth::create(int position, int groupID)
{
    const auto stateLock = ofxSCServer::lockState();
	ofxOscMessage m;

	ensureNodeID();
	creationRequested = true;
	
	m.setAddress("/s_new");
	m.addStringArg(name.c_str());
	m.addIntArg(nodeID);
	m.addIntArg(position);
	m.addIntArg(groupID);
	
	for (dictionary::const_iterator it = args.begin(); 
        it != args.end(); ++it)
	{
		const std::string& key = it->first;
		float value = it->second;

		m.addStringArg(key);
		m.addFloatArg(value);
	}
    args.clear();
    
    for (vecDictionary::const_iterator it = vecArgs.begin();
         it != vecArgs.end(); ++it)
    {
        const std::string& key = it->first;
        const std::vector<float>& value = it->second;
        
        m.addStringArg(key);
        m.addCharArg('[');
        for(auto &v : value) m.addFloatArg(v);
        m.addCharArg(']');
    }
    vecArgs.clear();
    
    for (strDictionary::const_iterator it = strArgs.begin();
         it != strArgs.end(); ++it)
    {
        const std::string& key = it->first;
        const std::string& value = it->second;
        
        m.addStringArg(key);
        m.addStringArg(value);
    }
    strArgs.clear();
    
    for (vecStrDictionary::const_iterator it = vecStrArgs.begin();
         it != vecStrArgs.end(); ++it)
    {
        const std::string& key = it->first;
        const std::vector<std::string>& value = it->second;
        
        m.addStringArg(key);
        m.addCharArg('[');
        for(auto &v : value) m.addStringArg(v);
        m.addCharArg(']');
    }
    vecStrArgs.clear();
    
    for (mapaDictionary::const_iterator it = mapaArgs.begin();
         it != mapaArgs.end(); it++)
    {
        const std::string& key = it->first;
        std::pair<int, int> value = it->second;
        
        m.addStringArg(key);
        m.addCharArg('[');
        for(int i = 0; i < value.second; i++) m.addStringArg("a" + ofToString(value.first + i));
        m.addCharArg(']');
    }
    mapaArgs.clear();
    
    getServer()->sendMsg(m);
    markPending();
}

void ofxSCSynth::createAndRun(int position, int groupID, bool run){
    const auto stateLock = ofxSCServer::lockState();
    ofxOscMessage m;

    //TODO: Reuse nodeIDs
    ensureNodeID();
    creationRequested = true;
    
    m.setAddress("/s_new");
    m.addStringArg(name.c_str());
    m.addIntArg(nodeID);
    m.addIntArg(position);
    m.addIntArg(groupID);
    
    for (dictionary::const_iterator it = args.begin();
        it != args.end(); ++it)
    {
        const std::string& key = it->first;
        float value = it->second;

        m.addStringArg(key);
        m.addFloatArg(value);
    }
    args.clear();
    
    for (vecDictionary::const_iterator it = vecArgs.begin();
         it != vecArgs.end(); ++it)
    {
        const std::string& key = it->first;
        const std::vector<float>& value = it->second;
        
        m.addStringArg(key);
        m.addCharArg('[');
        for(auto &v : value) m.addFloatArg(v);
        m.addCharArg(']');
    }
    vecArgs.clear();
    
    for (strDictionary::const_iterator it = strArgs.begin();
         it != strArgs.end(); ++it)
    {
        const std::string& key = it->first;
        const std::string& value = it->second;
        
        m.addStringArg(key);
        m.addStringArg(value);
    }
    strArgs.clear();
    
    for (vecStrDictionary::const_iterator it = vecStrArgs.begin();
         it != vecStrArgs.end(); ++it)
    {
        const std::string& key = it->first;
        const std::vector<std::string>& value = it->second;
        
        m.addStringArg(key);
        m.addCharArg('[');
        for(auto &v : value) m.addStringArg(v);
        m.addCharArg(']');
    }
    vecStrArgs.clear();
    
    for (mapaDictionary::const_iterator it = mapaArgs.begin();
         it != mapaArgs.end(); it++)
    {
        const std::string& key = it->first;
        std::pair<int, int> value = it->second;
        
        m.addStringArg(key);
        m.addCharArg('[');
        for(int i = 0; i < value.second; i++) m.addStringArg("a" + ofToString(value.first + i));
        m.addCharArg(']');
    }
    mapaArgs.clear();
    
    ofxOscMessage m2;
    m2.setAddress("/n_run");
    m2.addIntArg(nodeID);
    m2.addIntArg(run ? 1 : 0);
    
    ofxOscBundle bundle;
    bundle.addMessage(m);
    bundle.addMessage(m2);
    
    getServer()->sendBundle(bundle);
    markPending();
}

void ofxSCSynth::grain(int position, int groupID)
{
	const int previousID = nodeID;
	nodeID = -1;
	getServer()->reindexNode(this, previousID);
	create(position, groupID);
}

void ofxSCSynth::set(const std::string& arg, double value)
{
    const auto stateLock = ofxSCServer::lockState();
	if (isCreated())
	{
		ofxOscMessage m;
		m.setAddress("/n_set");
		m.addIntArg(nodeID);
		m.addStringArg(arg);
		m.addFloatArg(value);
		
        getServer()->sendMsg(m);
	}
    else
    {
        args[arg] = value;
    }
}

void ofxSCSynth::set(const std::string& arg, int value)
{
    const auto stateLock = ofxSCServer::lockState();
	
	if (isCreated())
	{
		ofxOscMessage m;
		m.setAddress("/n_set");
		m.addIntArg(nodeID);
		m.addStringArg(arg);
		m.addIntArg(value);
		
        getServer()->sendMsg(m);
	}
    else
    {
        args[arg] = value;
    }
}

void ofxSCSynth::set(const std::string& arg, const std::vector<float>& values)
{
    const auto stateLock = ofxSCServer::lockState();
   
    if (isCreated())
    {
        ofxOscMessage m;
        m.setAddress("/n_setn");
        m.addIntArg(nodeID);
        m.addStringArg(arg);
        m.addIntArg(values.size());
        for(auto &v : values) m.addFloatArg(v);
        
        getServer()->sendMsg(m);
	}
    else
    {
        vecArgs[arg] = values;
    }
}

void ofxSCSynth::set(const std::string& arg, const std::vector<int>& values)
{
    const auto stateLock = ofxSCServer::lockState();
    if (isCreated())
    {
        ofxOscMessage m;
        m.setAddress("/n_setn");
        m.addIntArg(nodeID);
        m.addStringArg(arg);
        m.addIntArg(values.size());
        for(auto &v : values) m.addIntArg(v);
        
        getServer()->sendMsg(m);
	}
    else
    {
        vecArgs[arg] = std::vector<float>(values.begin(), values.end());
    }
}

void ofxSCSynth::setMultiple(std::string arg, float value, int quantity){
    const auto stateLock = ofxSCServer::lockState();
    if (isCreated())
    {
        ofxOscMessage m;
        m.setAddress("/n_fill");
        m.addIntArg(nodeID);
        m.addStringArg(arg);
        m.addIntArg(quantity);
        m.addFloatArg(value);
        m.addFloatArg(value);

		getServer()->sendMsg(m);
	}
    else
    {
        vecArgs[arg] = std::vector<float>(quantity, value);
    }
}

void ofxSCSynth::setMultiple(std::string arg, int value, int quantity){
    const auto stateLock = ofxSCServer::lockState();
    if (isCreated())
    {
        ofxOscMessage m;
        m.setAddress("/n_fill");
        m.addIntArg(nodeID);
        m.addStringArg(arg);
        m.addIntArg(quantity);
        m.addIntArg(value);
        m.addIntArg(value);
        
		getServer()->sendMsg(m);
	}
    else
    {
        vecArgs[arg] = std::vector<float>(quantity, value);
    }
}

void ofxSCSynth::mapa(std::string arg, int value){
    const auto stateLock = ofxSCServer::lockState();
    if (isCreated())
    {
        ofxOscMessage m;
        m.setAddress("/n_mapa");
        m.addIntArg(nodeID);
        m.addStringArg(arg);
        m.addIntArg(value);
        
		getServer()->sendMsg(m);
	}
    else
    {
        mapaArgs[arg] = std::make_pair(value, 1);
    }
}

void ofxSCSynth::mapan(std::string arg, int value, int quantity){
    const auto stateLock = ofxSCServer::lockState();
    if (isCreated())
    {
        ofxOscMessage m;
        m.setAddress("/n_mapan");
        m.addIntArg(nodeID);
        m.addStringArg(arg);
        m.addIntArg(value);
        m.addIntArg(quantity);
        
		getServer()->sendMsg(m);
	}
    else
    {
        mapaArgs[arg] = std::make_pair(value, quantity);
    }
}

ofxOscMessage ofxSCSynth::setMessage(std::string arg, double value)
{
    ofxOscMessage m;
    m.setAddress("/n_set");
    m.addIntArg(nodeID);
    m.addStringArg(arg);
    m.addFloatArg(value);
    
    return m;
}

ofxOscMessage ofxSCSynth::setMessage(std::string arg, int value)
{
    ofxOscMessage m;
    m.setAddress("/n_set");
    m.addIntArg(nodeID);
    m.addStringArg(arg);
    m.addIntArg(value);
    
    return m;
}

ofxOscMessage ofxSCSynth::setMessage(std::string arg, std::vector<float> values)
{
    ofxOscMessage m;
    m.setAddress("/n_setn");
    m.addIntArg(nodeID);
    m.addStringArg(arg);
    m.addIntArg(values.size());
    for(auto &v : values) m.addFloatArg(v);
    
    return m;
}

ofxOscMessage ofxSCSynth::setMessage(std::string arg, std::vector<int> values)
{
    ofxOscMessage m;
    m.setAddress("/n_setn");
    m.addIntArg(nodeID);
    m.addStringArg(arg);
    m.addIntArg(values.size());
    for(auto &v : values) m.addIntArg(v);
    
    return m;
}

void ofxSCSynth::resendStoredArgs(){
    const auto stateLock = ofxSCServer::lockState();
    // Nothing has been sent for this synth yet: its stored controls are the
    // creation arguments of the coming /s_new. Sending them now would address
    // a node the server does not have ("Node not found") and lose them.
    if(!creationRequested) return;
    ofxOscMessage m;
    ofxOscMessage m_mapa;
    ofxOscMessage m_mapan;

    m.setAddress("/n_set");
    m.addIntArg(nodeID);

    m_mapa.setAddress("/n_mapa");
    m_mapa.addIntArg(nodeID);

    m_mapan.setAddress("/n_mapan");
    m_mapan.addIntArg(nodeID);

    // Scalar float/int args → /n_set  key value pairs
    for (dictionary::const_iterator it = args.begin();
        it != args.end(); ++it)
    {
        const std::string& key = it->first;
        float value = it->second;

        m.addStringArg(key);
        m.addFloatArg(value);
    }
    args.clear();

    // Vector float args → individual /n_setn messages. (ofxOscSenderReceiver
    // turns the '[' / ']' char args used by create() into OSC array type
    // tags, which scsynth accepts in /s_new; /n_setn is simply the clearer
    // command for a run of consecutive controls on a live synth.)
    std::vector<ofxOscMessage> setnMessages;
    for (vecDictionary::const_iterator it = vecArgs.begin();
         it != vecArgs.end(); ++it)
    {
        const std::string& key = it->first;
        const std::vector<float>& value = it->second;

        ofxOscMessage mSetn;
        mSetn.setAddress("/n_setn");
        mSetn.addIntArg(nodeID);
        mSetn.addStringArg(key);
        mSetn.addIntArg((int)value.size());
        for(auto &v : value) mSetn.addFloatArg(v);
        setnMessages.push_back(std::move(mSetn));
    }
    vecArgs.clear();

    for (strDictionary::const_iterator it = strArgs.begin();
         it != strArgs.end(); ++it)
    {
        const std::string& key = it->first;
        const std::string& value = it->second;

        m.addStringArg(key);
        m.addStringArg(value);
    }
    strArgs.clear();

    for (vecStrDictionary::const_iterator it = vecStrArgs.begin();
         it != vecStrArgs.end(); ++it)
    {
        const std::string& key = it->first;
        const std::vector<std::string>& value = it->second;

        m.addStringArg(key);
        m.addCharArg('[');
        for(auto &v : value) m.addStringArg(v);
        m.addCharArg(']');
    }
    vecStrArgs.clear();

    for (mapaDictionary::const_iterator it = mapaArgs.begin();
         it != mapaArgs.end(); it++)
    {
        const std::string& key = it->first;
        std::pair<int, int> value = it->second;

        if(value.second == 1){
            m_mapa.addStringArg(key);
            m_mapa.addIntArg(value.first);
        }else{
            m_mapan.addStringArg(key);
            m_mapan.addIntArg(value.first);
            m_mapan.addIntArg(value.second);
        }
    }
    mapaArgs.clear();

    ofxOscBundle b;
    if(m.getNumArgs() > 1) b.addMessage(m);
    for(auto& sm : setnMessages) b.addMessage(sm);
    if(m_mapa.getNumArgs() > 1) b.addMessage(m_mapa);
    if(m_mapan.getNumArgs() > 1) b.addMessage(m_mapan);

    if(b.getMessageCount() > 0){
        getServer()->sendBundle(b);
    }
}
